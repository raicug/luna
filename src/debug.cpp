#include "runtime.hpp"

#include <luna/debug.hpp>

#include <lua.h>
#include <luacode.h>
#include <lualib.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace luna {
namespace detail {
Task *TaskOf(Runtime &R, lua_State *L);

struct DebugCore {
  explicit DebugCore(Runtime &InR) : R(InR) {}

  Runtime &R;
  // Every chunk loaded while the debugger exists: function to chunk name, in a
  // table with weak keys, so tracking a chunk does not keep it alive.
  int ChunksRef = LUA_NOREF;
  std::vector<Breakpoint> Points;
  std::uint32_t NextId = 1;
  PauseHandler Handler;
  std::atomic<bool> PauseWanted{false};

  ResumeAction Step = ResumeAction::Continue;
  lua_State *StepThread = nullptr;
  int StepDepth = 0;
  int StepLine = 0;
  lua_State *Stepping = nullptr;
  // After breaking out of the interpreter, the scheduler resumes the thread at
  // the same instruction, so the hook that paused it fires again there once;
  // that call is skipped.
  struct {
    lua_State *Thread = nullptr;
    int Depth = 0;
    int Line = 0;
  } Skip;
  bool InHandler = false;

  bool ConsumeSkip(lua_State *L, int Line) {
    if (Skip.Thread != L)
      return false;
    const bool Same = Skip.Depth == lua_stackdepth(L) && Skip.Line == Line;
    Skip = {};
    return Same;
  }

  // Only the running task's own coroutine is broken out of: a coroutine it
  // resumed would pass the break on to a caller that may not take it.
  bool CanBreak(lua_State *L) const {
    return R.HasRunning && R.RunningIndex < R.Tasks.size() &&
           R.Tasks[R.RunningIndex].Co == L && lua_isyieldable(L) != 0;
  }

  void Pause(lua_State *L, int Line, PauseReason Reason, std::uint32_t Hit,
             bool InStep, bool AtBreak);
  void Apply(lua_State *L, int Line, ResumeAction Action, bool InStep,
             bool AtBreak);
  void Apply(lua_State *L, const Breakpoint &Point, bool Enable);
  void Refresh(const std::string &Chunk);
};

namespace {
std::string ChunkOf(const lua_Debug &Frame) {
  if (Frame.what && Frame.what[0] == 'C')
    return "[C]";
  return Frame.short_src;
}

std::string TypeNameAt(lua_State *L, int Index) {
  const int Type = lua_type(L, Index);
  if ((Type == LUA_TUSERDATA || Type == LUA_TTABLE) &&
      lua_getmetatable(L, Index)) {
    lua_rawgetfield(L, -1, "__type");
    std::string Named;
    if (lua_type(L, -1) == LUA_TSTRING)
      Named = lua_tostring(L, -1);
    lua_pop(L, 2);
    if (!Named.empty())
      return Named;
  }
  return lua_typename(L, Type);
}

// A display form that runs no metamethod.
DebugVariable Describe(lua_State *L, int Index, const char *Name) {
  DebugVariable Variable;
  Variable.Name = Name ? Name : "";
  Variable.Type = TypeNameAt(L, Index);
  switch (lua_type(L, Index)) {
  case LUA_TNIL:
    Variable.Value = "nil";
    break;
  case LUA_TBOOLEAN:
    Variable.Value = lua_toboolean(L, Index) ? "true" : "false";
    break;
  case LUA_TNUMBER: {
    lua_pushvalue(L, Index);
    Variable.Value = lua_tostring(L, -1);
    lua_pop(L, 1);
    break;
  }
  case LUA_TSTRING: {
    std::size_t Length = 0;
    const char *Text = lua_tolstring(L, Index, &Length);
    Variable.Value = "\"" + std::string(Text, std::min<std::size_t>(Length, 200)) +
                     (Length > 200 ? "...\"" : "\"");
    break;
  }
  default: {
    char Address[32];
    std::snprintf(Address, sizeof(Address), "%p", lua_topointer(L, Index));
    Variable.Value = Variable.Type + ": " + Address;
    break;
  }
  }
  return Variable;
}

// Runs Job in a protected call on the paused thread, so an error (out of
// memory, a failing tostring) comes back as text instead of unwinding the
// paused script. Inside, the paused function is one level further down.
template <class F> bool Protected(lua_State *L, F &&Job, std::string &Failure) {
  using Body = std::remove_reference_t<F>;
  struct Context {
    Body *Work;
    std::string *Failure;
  } Pass{&Job, &Failure};
  if (!lua_checkstack(L, 4)) {
    Failure = "the stack is full";
    return false;
  }
  lua_pushcfunction(
      L,
      [](lua_State *State) -> int {
        auto *Passed = static_cast<Context *>(lua_touserdata(State, 1));
        lua_remove(State, 1);
        try {
          (*Passed->Work)(State);
        } catch (const std::exception &Thrown) {
          luaL_error(State, "%s", Thrown.what());
        }
        return 0;
      },
      "luna.debug");
  lua_pushlightuserdata(L, &Pass);
  if (lua_pcall(L, 1, 0, 0) == 0)
    return true;
  const char *Message = lua_tostring(L, -1);
  Failure = Message ? Message : "unknown error";
  lua_pop(L, 1);
  return false;
}

int EvaluateIn(lua_State *L, int Level, std::string_view Source) {
  lua_Debug Frame;
  if (!lua_getinfo(L, Level, "f", &Frame))
    luaL_error(L, "there is no frame at level %d", Level - 1);
  const int Function = lua_gettop(L);
  lua_createtable(L, 0, 8);
  const int Scope = lua_gettop(L);
  // Upvalues first, so a local of the same name wins.
  if (!lua_iscfunction(L, Function)) {
    for (int Slot = 1;; ++Slot) {
      const char *Name = lua_getupvalue(L, Function, Slot);
      if (!Name)
        break;
      if (*Name)
        lua_setfield(L, Scope, Name);
      else
        lua_pop(L, 1);
    }
  }
  for (int Slot = 1;; ++Slot) {
    const char *Name = lua_getlocal(L, Level, Slot);
    if (!Name)
      break;
    if (*Name && *Name != '(')
      lua_setfield(L, Scope, Name);
    else
      lua_pop(L, 1);
  }
  lua_createtable(L, 0, 1);
  lua_getfenv(L, Function);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, Scope);

  const int Base = lua_gettop(L);
  std::string Error;
  std::size_t Size = 0;
  const std::string AsExpression = "return " + std::string(Source);
  char *Bytecode =
      luau_compile(AsExpression.data(), AsExpression.size(), nullptr, &Size);
  if (!Bytecode)
    luaL_error(L, "the expression did not compile");
  int Loaded = luau_load(L, "=eval", Bytecode, Size, Scope);
  std::free(Bytecode);
  if (Loaded != 0) {
    // Not an expression: run it as a statement.
    lua_pop(L, 1);
    Bytecode = luau_compile(Source.data(), Source.size(), nullptr, &Size);
    if (!Bytecode)
      luaL_error(L, "the expression did not compile");
    Loaded = luau_load(L, "=eval", Bytecode, Size, Scope);
    std::free(Bytecode);
    if (Loaded != 0)
      lua_error(L);
  }
  lua_call(L, 0, LUA_MULTRET);
  return lua_gettop(L) - Base;
}
} // namespace

void DebugCore::Apply(lua_State *L, const Breakpoint &Point, bool Enable) {
  (void)L;
  // Done on the main thread under a guard: patching allocates.
  std::string Fault;
  (void)RunGuarded(
      R,
      [&] {
        lua_State *Main = R.L;
        lua_rawgeti(Main, LUA_REGISTRYINDEX, ChunksRef);
        const int Table = lua_gettop(Main);
        lua_pushnil(Main);
        while (lua_next(Main, Table) != 0) {
          if (lua_type(Main, -1) == LUA_TSTRING &&
              Point.Chunk == lua_tostring(Main, -1) &&
              lua_type(Main, -2) == LUA_TFUNCTION) {
            const int Got = lua_breakpoint(Main, -2, Point.Line, Enable);
            if (Enable) {
              for (Breakpoint &Entry : Points) {
                if (Entry.Id == Point.Id && (Entry.ResolvedLine <= 0 || Got > 0))
                  Entry.ResolvedLine = Got;
              }
            }
          }
          lua_pop(Main, 1);
        }
        lua_pop(Main, 1);
      },
      Fault);
}

// Breakpoints on one line share one patch, so after one goes, the rest of the
// chunk's are put back.
void DebugCore::Refresh(const std::string &Chunk) {
  for (const Breakpoint &Point : Points) {
    if (Point.Chunk == Chunk && Point.Enabled)
      Apply(R.L, Point, true);
  }
}

void DebugCore::Pause(lua_State *L, int Line, PauseReason Reason,
                      std::uint32_t Hit, bool InStep, bool AtBreak) {
  PausedScript Script;
  Script.VM_ = L;
  Script.Reason_ = Reason;
  Script.Hit_ = Hit;
  Script.Line_ = Line;
  if (const Task *Owner = TaskOf(R, L))
    Script.Task_ = Owner->Id;
  lua_Debug Frame;
  if (lua_getinfo(L, 0, "sl", &Frame)) {
    Script.Chunk_ = ChunkOf(Frame);
    if (Line <= 0)
      Script.Line_ = Frame.currentline;
  }

  Step = ResumeAction::Continue;
  StepThread = nullptr;
  ResumeAction Action = ResumeAction::Continue;
  InHandler = true;
  if (Handler) {
    try {
      Action = Handler(Script);
    } catch (...) {
      Action = ResumeAction::Continue;
    }
  }
  InHandler = false;
  // The handler may have detached the debugger.
  if (R.Debug.get() != this)
    return;
  Apply(L, Script.Line_, Action, InStep, AtBreak);
}

void DebugCore::Apply(lua_State *L, int Line, ResumeAction Action, bool InStep,
                      bool AtBreak) {
  const bool Breakable = CanBreak(L);
  if (Action == ResumeAction::Continue) {
    if (Stepping != L)
      return;
    // Back to the fast interpreter: break out, and the scheduler resumes the
    // thread at once without single-stepping.
    lua_singlestep(L, 0);
    Stepping = nullptr;
    if (Breakable && (InStep || AtBreak)) {
      if (AtBreak)
        Skip = {L, lua_stackdepth(L), Line};
      lua_break(L);
    }
    return;
  }

  Step = Action;
  StepThread = L;
  StepDepth = lua_stackdepth(L);
  StepLine = Line;
  if (Stepping == L || InStep) {
    Stepping = L;
    return;
  }
  if (Stepping)
    lua_singlestep(Stepping, 0);
  lua_singlestep(L, 1);
  Stepping = L;
  // The interpreter reads the flag when it is entered, so break out and let
  // the scheduler enter it again. Where a break is not allowed (a call the host
  // made), stepping starts the next time the thread enters the interpreter.
  if (Breakable) {
    Skip = {L, StepDepth, Line};
    lua_break(L);
  }
}

namespace {
void OnBreak(lua_State *L, lua_Debug *Hook) {
  Runtime *R = RuntimeFromLua(L);
  if (!R || !R->Debug)
    return;
  DebugCore &Debug = *R->Debug;
  if (Debug.InHandler || Debug.ConsumeSkip(L, Hook->currentline))
    return;
  lua_Debug Frame;
  if (!lua_getinfo(L, 0, "s", &Frame))
    return;
  const std::string Chunk = ChunkOf(Frame);
  Breakpoint *Hit = nullptr;
  for (Breakpoint &Point : Debug.Points) {
    if (Point.Enabled && Point.Chunk == Chunk &&
        (Point.ResolvedLine == Hook->currentline ||
         Point.Line == Hook->currentline)) {
      Hit = &Point;
      break;
    }
  }
  if (!Hit)
    return;
  if (!Hit->Condition.empty()) {
    bool Truthy = true;
    std::string Failure;
    const std::string Condition = Hit->Condition;
    Debug.InHandler = true;
    const bool Ran = Protected(
        L,
        [&](lua_State *State) {
          const int Count = EvaluateIn(State, 1, Condition);
          Truthy = Count > 0 && lua_toboolean(State, -Count) != 0;
        },
        Failure);
    Debug.InHandler = false;
    if (Ran && !Truthy)
      return;
  }
  ++Hit->Hits;
  Debug.Pause(L, Hook->currentline, PauseReason::Breakpoint, Hit->Id, false,
              true);
}

void OnStep(lua_State *L, lua_Debug *Hook) {
  Runtime *R = RuntimeFromLua(L);
  if (!R || !R->Debug)
    return;
  DebugCore &Debug = *R->Debug;
  if (Debug.InHandler || Debug.ConsumeSkip(L, Hook->currentline))
    return;
  if (Debug.Step == ResumeAction::Continue || Debug.StepThread != L)
    return;
  const int Depth = lua_stackdepth(L);
  const int Line = Hook->currentline;
  bool Stop = false;
  switch (Debug.Step) {
  case ResumeAction::StepIn:
    Stop = Depth != Debug.StepDepth || Line != Debug.StepLine;
    break;
  case ResumeAction::StepOver:
    Stop = Depth < Debug.StepDepth ||
           (Depth == Debug.StepDepth && Line != Debug.StepLine);
    break;
  case ResumeAction::StepOut:
    Stop = Depth < Debug.StepDepth;
    break;
  case ResumeAction::Continue:
    break;
  }
  if (Stop)
    Debug.Pause(L, Line, PauseReason::Step, 0, true, false);
}
} // namespace

void ToolDelete::operator()(DebugCore *Core) const noexcept { delete Core; }

bool DebugPauseWanted(const Runtime &R) noexcept {
  return R.Debug->PauseWanted.load(std::memory_order_relaxed);
}

void DebugInterrupt(Runtime &R, lua_State *L) {
  DebugCore &Debug = *R.Debug;
  if (Debug.InHandler ||
      !Debug.PauseWanted.exchange(false, std::memory_order_acq_rel))
    return;
  DisarmInterruptIfIdle(R);
  lua_Debug Frame;
  const int Line = lua_getinfo(L, 0, "l", &Frame) ? Frame.currentline : 0;
  Debug.Pause(L, Line, PauseReason::Pause, 0, false, false);
}

void DebugForget(Runtime &R, lua_State *Thread) noexcept {
  DebugCore &Debug = *R.Debug;
  if (Debug.StepThread == Thread) {
    Debug.Step = ResumeAction::Continue;
    Debug.StepThread = nullptr;
  }
  if (Debug.Stepping == Thread)
    Debug.Stepping = nullptr;
  if (Debug.Skip.Thread == Thread)
    Debug.Skip = {};
}

void DebugNoteChunk(Runtime &R, lua_State *L, const char *Name) {
  DebugCore &Debug = *R.Debug;
  if (Debug.ChunksRef == LUA_NOREF || !lua_checkstack(L, 3))
    return;
  const int Function = lua_gettop(L);
  lua_rawgeti(L, LUA_REGISTRYINDEX, Debug.ChunksRef);
  lua_pushvalue(L, Function);
  lua_pushstring(L, Name);
  lua_rawset(L, -3);
  lua_pop(L, 1);
  for (Breakpoint &Point : Debug.Points) {
    if (!Point.Enabled || Point.Chunk != Name)
      continue;
    const int Got = lua_breakpoint(L, Function, Point.Line, 1);
    if (Point.ResolvedLine <= 0 || Got > 0)
      Point.ResolvedLine = Got;
  }
}

int ResumeAfterBreak(Runtime &R, lua_State *Co) {
  int Status = LUA_BREAK;
  while (Status == LUA_BREAK)
    Status = lua_resume(Co, R.L, 0);
  return Status;
}

void DebugRelease(Runtime &R) noexcept {
  if (R.L) {
    lua_Callbacks *Callbacks = lua_callbacks(R.L);
    Callbacks->debugbreak = nullptr;
    Callbacks->debugstep = nullptr;
  }
  R.Debug.reset();
}
} // namespace detail

std::vector<StackFrame> PausedScript::Frames() const {
  std::vector<StackFrame> List;
  auto *L = static_cast<lua_State *>(VM_);
  if (!L)
    return List;
  std::string Failure;
  (void)detail::Protected(
      L,
      [&](lua_State *State) {
        lua_Debug Frame;
        for (int Level = 1; lua_getinfo(State, Level, "sln", &Frame); ++Level) {
          StackFrame One;
          One.Level = Level - 1;
          One.Native = Frame.what && Frame.what[0] == 'C';
          One.Function = Frame.name && *Frame.name ? Frame.name : "<anonymous>";
          One.Chunk = detail::ChunkOf(Frame);
          One.Line = One.Native ? 0 : Frame.currentline;
          One.LineDefined = One.Native ? 0 : Frame.linedefined;
          List.push_back(std::move(One));
        }
      },
      Failure);
  return List;
}

std::vector<DebugVariable> PausedScript::Locals(int Level) const {
  std::vector<DebugVariable> List;
  auto *L = static_cast<lua_State *>(VM_);
  if (!L || Level < 0)
    return List;
  std::string Failure;
  (void)detail::Protected(
      L,
      [&](lua_State *State) {
        for (int Slot = 1;; ++Slot) {
          const char *Name = lua_getlocal(State, Level + 1, Slot);
          if (!Name)
            break;
          if (*Name && *Name != '(')
            List.push_back(detail::Describe(State, -1, Name));
          lua_pop(State, 1);
        }
      },
      Failure);
  return List;
}

std::vector<DebugVariable> PausedScript::Upvalues(int Level) const {
  std::vector<DebugVariable> List;
  auto *L = static_cast<lua_State *>(VM_);
  if (!L || Level < 0)
    return List;
  std::string Failure;
  (void)detail::Protected(
      L,
      [&](lua_State *State) {
        lua_Debug Frame;
        if (!lua_getinfo(State, Level + 1, "f", &Frame))
          return;
        const int Function = lua_gettop(State);
        for (int Slot = 1;; ++Slot) {
          const char *Name = lua_getupvalue(State, Function, Slot);
          if (!Name)
            break;
          List.push_back(detail::Describe(State, -1, Name));
          lua_pop(State, 1);
        }
        lua_pop(State, 1);
      },
      Failure);
  return List;
}

Outcome<std::string> PausedScript::Evaluate(std::string_view Expression,
                                            int Level) const {
  auto *L = static_cast<lua_State *>(VM_);
  if (!L || Level < 0)
    return Outcome<std::string>(ErrorDiagnostic(
        ErrorCategory::Runtime, "the script is not paused here"));
  std::string Text;
  std::string Failure;
  const bool Ran = detail::Protected(
      L,
      [&](lua_State *State) {
        const int Count = detail::EvaluateIn(State, Level + 1, Expression);
        for (int Index = -Count; Index < 0; ++Index) {
          std::size_t Length = 0;
          const char *Piece = luaL_tolstring(State, Index, &Length);
          if (!Text.empty())
            Text += ", ";
          Text.append(Piece, Length);
          lua_pop(State, 1);
        }
      },
      Failure);
  if (!Ran)
    return Outcome<std::string>(
        ErrorDiagnostic(ErrorCategory::Runtime, std::move(Failure)));
  return Outcome<std::string>(std::move(Text));
}

bool Debugger::IsValid() const noexcept {
  return Core() != nullptr;
}

detail::DebugCore *Debugger::Core() const noexcept {
  if (!Runtime_ || !Life_ || !Life_->Alive.load(std::memory_order_acquire))
    return nullptr;
  return Runtime_->Debug.get();
}

std::uint32_t Debugger::SetBreakpoint(std::string_view Chunk, int Line,
                                      std::string Condition) {
  detail::DebugCore *Debug = Core();
  if (!Debug || Line <= 0)
    return 0;
  Breakpoint Point;
  Point.Id = Debug->NextId++;
  Point.Chunk = std::string(Chunk);
  Point.Line = Line;
  Point.Condition = std::move(Condition);
  Debug->Points.push_back(Point);
  Debug->Apply(Runtime_->L, Point, true);
  return Point.Id;
}

bool Debugger::RemoveBreakpoint(std::uint32_t Id) {
  detail::DebugCore *Debug = Core();
  if (!Debug)
    return false;
  const auto Found =
      std::find_if(Debug->Points.begin(), Debug->Points.end(),
                   [Id](const Breakpoint &Point) { return Point.Id == Id; });
  if (Found == Debug->Points.end())
    return false;
  const Breakpoint Gone = *Found;
  Debug->Points.erase(Found);
  Debug->Apply(Runtime_->L, Gone, false);
  Debug->Refresh(Gone.Chunk);
  return true;
}

bool Debugger::EnableBreakpoint(std::uint32_t Id, bool Enabled) {
  detail::DebugCore *Debug = Core();
  if (!Debug)
    return false;
  for (Breakpoint &Point : Debug->Points) {
    if (Point.Id != Id)
      continue;
    if (Point.Enabled != Enabled) {
      Point.Enabled = Enabled;
      Debug->Apply(Runtime_->L, Point, Enabled);
      if (!Enabled)
        Debug->Refresh(Point.Chunk);
    }
    return true;
  }
  return false;
}

void Debugger::ClearBreakpoints() {
  detail::DebugCore *Debug = Core();
  if (!Debug)
    return;
  const std::vector<Breakpoint> Gone = std::move(Debug->Points);
  Debug->Points.clear();
  for (const Breakpoint &Point : Gone)
    Debug->Apply(Runtime_->L, Point, false);
}

std::vector<Breakpoint> Debugger::Breakpoints() const {
  detail::DebugCore *Debug = Core();
  return Debug ? Debug->Points : std::vector<Breakpoint>();
}

void Debugger::SetPauseHandler(PauseHandler Handler) {
  if (detail::DebugCore *Debug = Core())
    Debug->Handler = std::move(Handler);
}

void Debugger::RequestPause() {
  detail::DebugCore *Debug = Core();
  if (!Debug)
    return;
  Debug->PauseWanted.store(true, std::memory_order_release);
  detail::ArmInterrupt(Runtime_->L);
}

void Debugger::Detach() {
  detail::DebugCore *Debug = Core();
  if (!Debug)
    return;
  ClearBreakpoints();
  if (Debug->Stepping)
    lua_singlestep(Debug->Stepping, 0);
  if (Debug->ChunksRef != LUA_NOREF)
    luna::detail::Unpin(Runtime_->L, Debug->ChunksRef);
  Debug->PauseWanted.store(false, std::memory_order_release);
  detail::DebugRelease(*Runtime_);
  detail::DisarmInterruptIfIdle(*Runtime_);
}

Debugger State::Debug() {
  if (!IsReady())
    return Debugger();
  detail::Runtime &R = *Core;
  if (!R.Debug) {
    std::unique_ptr<detail::DebugCore, detail::ToolDelete> Made(
        new detail::DebugCore(R));
    std::string Fault;
    int Chunks = LUA_NOREF;
    const bool Ok = detail::RunGuarded(
        R,
        [&] {
          lua_createtable(R.L, 0, 8);
          lua_createtable(R.L, 0, 1);
          lua_pushstring(R.L, "k");
          lua_setfield(R.L, -2, "__mode");
          lua_setmetatable(R.L, -2);
          Chunks = luna::detail::PinTop(R.L);
        },
        Fault);
    if (!Ok)
      return Debugger();
    Made->ChunksRef = Chunks;
    R.Debug = std::move(Made);
    // Both hooks are free until something calls them: a breakpoint's patched
    // instruction, or a thread the debugger set to single-step.
    lua_Callbacks *Callbacks = lua_callbacks(R.L);
    Callbacks->debugbreak = &detail::OnBreak;
    Callbacks->debugstep = &detail::OnStep;
  }
  return Debugger(&R, R.Token);
}
} // namespace luna
