#include <luna/state.hpp>

#include "runtime.hpp"

#include <lua.h>
#include <luacode.h>
#include <lualib.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <utility>

namespace luna {
namespace {
constexpr const char *kChunkName = "=luna";
}

namespace detail {
struct ChunkState {
  lua_State *VM = nullptr;
  Runtime *R = nullptr;
  std::shared_ptr<Liveness> Life;
  int FunctionRef = LUA_NOREF;
  std::string Name;
  bool Compiled = false;
  ErrorDiagnostic Failure;

  ~ChunkState() {
    // The state may be gone already; then closing it freed the function.
    if (FunctionRef != LUA_NOREF && VM && Life &&
        Life->Alive.load(std::memory_order_acquire))
      luna::detail::Unpin(VM, FunctionRef);
  }
};

namespace {
// Luau calls this at every safepoint (loop back edges, calls and returns), and
// lua_error here unwinds the running coroutine. It serves both a host
// RequestInterrupt and the budget, and it is cheap enough to leave armed.
void InterruptHook(lua_State *L, int Gc) {
  // A collector step is not a place to raise an error.
  if (Gc >= 0)
    return;

  detail::Runtime *R = detail::RuntimeFromLua(L);
  if (!R)
    return;

  bool Stop = R->Stop.load(std::memory_order_acquire);
  if (!Stop && R->Steps != 0 && --R->Steps == 0) {
    R->BudgetTripped = true;
    R->RequestStop("instruction budget exhausted");
    Stop = true;
  }

  if (!Stop)
    return;

  const std::string Reason = R->StopText();
  // A safepoint runs with the frame full, so the push below needs room made.
  if (!lua_checkstack(L, 2))
    return;
  lua_pushlstring(L, Reason.data(), Reason.size());
  lua_error(L);
}

int GuardEntry(lua_State *L) {
  const auto *Job = static_cast<const GuardJob *>(lua_touserdata(L, 1));
  try {
    Job->Run(Job->Context);
  } catch (const MarshalError &Thrown) {
    luaL_error(L, "%s", Thrown.what());
  }
  return 0;
}

bool CompileInto(lua_State *Target, std::string_view Source,
                 std::string_view Name, std::string &Error) {
  std::size_t BytecodeSize = 0;
  char *Bytecode =
      luau_compile(Source.data(), Source.size(), nullptr, &BytecodeSize);
  if (!Bytecode) {
    Error = "compilation failed to produce bytecode";
    return false;
  }

  const std::string Chunk =
      Name.empty() ? std::string(kChunkName) : "=" + std::string(Name);
  const int Status =
      luau_load(Target, Chunk.c_str(), Bytecode, BytecodeSize, 0);

  std::free(Bytecode);
  if (Status == 0)
    return true;

  const char *Message = lua_tostring(Target, -1);
  Error = Message ? Message : "compilation failed";
  lua_pop(Target, 1);
  return false;
}

// Luau prefixes a runtime error with "chunk:line: ", so it is split out here.
bool SplitLocation(const std::string &Text, std::string &Chunk, int &Line) {
  const std::size_t Marker = Text.find(": ");
  if (Marker == std::string::npos || Marker == 0)
    return false;

  const std::size_t Colon = Text.rfind(':', Marker - 1);
  if (Colon == std::string::npos || Colon + 1 == Marker)
    return false;

  for (std::size_t Index = Colon + 1; Index < Marker; ++Index) {
    if (Text[Index] < '0' || Text[Index] > '9')
      return false;
  }

  Chunk = Text.substr(0, Colon);
  Line = std::atoi(Text.c_str() + Colon + 1);
  return !Chunk.empty() && Line > 0;
}

ErrorDiagnostic Diagnose(ErrorCategory Category, std::string Text) {
  std::string Chunk;
  int Line = 0;
  if (!SplitLocation(Text, Chunk, Line))
    return ErrorDiagnostic(Category, std::move(Text));
  return ErrorDiagnostic(Category, std::move(Text), std::move(Chunk), Line,
                         std::string());
}

// A coroutine that failed keeps its frames, so the traceback is read from it
// here, once, and only for an error that reached the host.
ErrorDiagnostic MakeError(lua_State *L, ErrorCategory Category) {
  const char *Message = lua_tostring(L, -1);
  std::string Text = Message ? Message : "unknown error";
  lua_pop(L, 1);

  const char *Trace = lua_debugtrace(L);
  ErrorDiagnostic Parsed = Diagnose(Category, std::move(Text));
  if (!Trace || !*Trace)
    return Parsed;
  return ErrorDiagnostic(Parsed.Category(), Parsed.Message(), Parsed.Chunk(),
                         Parsed.Line(), std::string(Trace));
}
} // namespace
} // namespace detail

namespace detail {
bool RunGuardedJob(Runtime &R, const GuardJob &Job, std::string &Failure) {
  lua_State *L = R.L;
  const int Base = lua_gettop(L);
  lua_rawgeti(L, LUA_REGISTRYINDEX, R.GuardRef);
  lua_pushlightuserdata(L, const_cast<GuardJob *>(&Job));
  const int Status = lua_pcall(L, 1, 0, 0);
  if (Status == 0) {
    lua_settop(L, Base);
    return true;
  }

  const char *Message = lua_tostring(L, -1);
  Failure = Message ? Message : "unknown error";
  lua_settop(L, Base);
  return false;
}
} // namespace detail

State *StateFromVM(void *VM) noexcept {
  detail::Runtime *R = detail::RuntimeFromLua(static_cast<lua_State *>(VM));
  return R ? R->Owner : nullptr;
}

bool SuspendCurrentChunk(void *VM, double DelaySeconds) {
  (void)VM;
  detail::SuspensionRequested = true;
  detail::SuspensionDelay = DelaySeconds > 0.0 ? DelaySeconds : 0.0;
  detail::SuspensionKey = nullptr;
  detail::SuspensionElapsed = false;
  return true;
}

bool SuspendCurrentChunkUntil(void *VM, const void *Key) {
  (void)VM;
  detail::SuspensionRequested = true;
  detail::SuspensionDelay = 0.0;
  detail::SuspensionKey = Key;
  return true;
}

namespace detail {
void NoteDue(Runtime &R, double Due) noexcept {
  if (Due < R.NextDue)
    R.NextDue = Due;
}

// Appends a task and indexes it. Returns its index.
std::size_t AddTask(Runtime &R, Task Entry) {
  const double Due = Entry.Due;
  R.Tasks.push_back(std::move(Entry));
  NoteDue(R, Due);
  return R.Tasks.size() - 1;
}

// Parks a task on Key, or unparks it with null, keeping the counts in step.
void SetWaitKey(Runtime &R, Task &Entry, const void *Key) {
  if (Entry.WaitKey == Key)
    return;
  if (Entry.WaitKey) {
    const auto Found = R.WaitCounts.find(Entry.WaitKey);
    if (Found != R.WaitCounts.end() && --Found->second == 0)
      R.WaitCounts.erase(Found);
  }
  Entry.WaitKey = Key;
  if (Key)
    ++R.WaitCounts[Key];
}

// The task a coroutine belongs to, if the scheduler already knows it.
Task *TaskOf(Runtime &R, lua_State *L) {
  if (R.HasRunning && R.RunningIndex < R.Tasks.size()) {
    Task &Running = R.Tasks[R.RunningIndex];
    if (!Running.Dead && Running.Co == L)
      return &Running;
  }
  for (Task &Entry : R.Tasks) {
    if (!Entry.Dead && Entry.Co == L)
      return &Entry;
  }
  return nullptr;
}

// A coroutine a script made (coroutine.wrap) is not a task until it waits. From
// then on the scheduler resumes it, and whoever resumed it first sees it yield.
Task *Adopt(Runtime &R, lua_State *L) {
  lua_checkstack(L, 2);
  lua_pushthread(L);
  lua_xmove(L, R.L, 1);
  Task Entry;
  Entry.Co = L;
  Entry.ThreadRef = luna::detail::PinTop(R.L);
  Entry.Id = R.NextId++;
  Entry.Adopted = true;
  return &R.Tasks[AddTask(R, std::move(Entry))];
}

lua_State *AcquireCallThread(lua_State *Main) {
  Runtime *R = RuntimeFromLua(Main);
  if (R && R->SpareThread && !R->SpareBusy) {
    R->SpareBusy = true;
    return R->SpareThread;
  }
  lua_State *Thread = lua_newthread(Main);
  if (R && !R->SpareThread) {
    // Pinned for the life of the state, so it can be handed out again.
    lua_pushvalue(Main, -1);
    (void)luna::detail::PinTop(Main);
    R->SpareThread = Thread;
    R->SpareBusy = true;
  }
  return Thread;
}

void ReleaseCallThread(lua_State *Main, lua_State *Thread, int Base) noexcept {
  lua_settop(Thread, 0);
  Runtime *R = RuntimeFromLua(Main);
  if (R && Thread == R->SpareThread)
    R->SpareBusy = false;
  lua_settop(Main, Base);
}

bool CompleteSuspension(lua_State *L) {
  if (!SuspensionRequested)
    return false;

  const double Delay = SuspensionDelay;
  const void *Key = SuspensionKey;
  const bool Elapsed = SuspensionElapsed;
  ClearSuspensionRequest();
  Runtime *R = RuntimeFromLua(L);
  if (!R)
    return false;

  Task *Entry = TaskOf(*R, L);
  if (!Entry)
    Entry = Adopt(*R, L);

  Entry->Elapsed = Elapsed && !Key;
  Entry->Since = R->Clock;
  if (Key) {
    SetWaitKey(*R, *Entry, Key);
    Entry->Due = std::numeric_limits<double>::infinity();
  } else {
    SetWaitKey(*R, *Entry, nullptr);
    Entry->Due = R->Clock + Delay;
    NoteDue(*R, Entry->Due);
  }
  return true;
}
} // namespace detail

State::State() : State(StateOptions{}) {}

State::State(StateOptions Options)
    : Core(std::make_unique<detail::Runtime>(this)) {
  Core->Settings = Options;
  Core->Memory.Limit = Options.MemoryLimitBytes;
  lua_State *L = lua_newstate(&detail::LunaAllocate, &Core->Memory);
  if (!L)
    return;

  luaL_openlibs(L);
  if (Options.StripUnsafeLibs) {
    // Luau's os library is clock, time, date and difftime, so it stays.
    for (const char *Name : {"io", "package", "debug"}) {
      lua_pushnil(L);
      lua_setglobal(L, Name);
    }
  }

  if (Options.Sandbox)
    luaL_sandbox(L);

  Core->L = L;
  Core->World.Attach(L);
  lua_pushcfunction(L, &detail::GuardEntry, "luna_guard");
  Core->GuardRef = luna::detail::PinTop(L);
  lua_Callbacks *Callbacks = lua_callbacks(L);
  Callbacks->userdata = Core.get();
  // Without a budget the hook is installed on the first RequestInterrupt, so a
  // state that never asks to be stopped pays nothing at its safepoints.
  if (Options.InstructionBudget != 0)
    Callbacks->interrupt = &detail::InterruptHook;
}

std::size_t State::MemoryUsed() const noexcept {
  return Core ? Core->Memory.Used : 0;
}

const StateOptions &State::Options() const noexcept {
  static const StateOptions Default{};
  return Core ? Core->Settings : Default;
}

void State::Sandbox() {
  if (!IsReady())
    return;
  luaL_sandbox(Core->L);
}

State::~State() = default;

State::State(State &&Other) noexcept : Core(std::move(Other.Core)) {
  if (Core) {
    Core->Owner = this;
    if (Core->L) {
      lua_Callbacks *Callbacks = lua_callbacks(Core->L);
      Callbacks->userdata = Core.get();
    }
  }
}

State &State::operator=(State &&Other) noexcept {
  if (this == &Other)
    return *this;
  Core = std::move(Other.Core);
  if (Core) {
    Core->Owner = this;
    if (Core->L) {
      lua_Callbacks *Callbacks = lua_callbacks(Core->L);
      Callbacks->userdata = Core.get();
    }
  }
  return *this;
}

bool State::IsReady() const noexcept {
  return Core && Core->L != nullptr;
}

BindingRegistry State::Bindings() {
  if (!Core)
    return BindingRegistry();
  return BindingRegistry(Core.get(), Core->Token);
}

namespace detail {
State *OwnerOf(Runtime *Core) noexcept {
  return Core ? Core->Owner : nullptr;
}
} // namespace detail

std::shared_ptr<detail::Liveness> State::Life() const noexcept {
  return Core ? Core->Token : nullptr;
}

detail::Runtime *State::GetRuntime() noexcept {
  return Core.get();
}

namespace {
int ResumeTask(detail::Runtime &R, std::size_t Index, int Arguments = 0) {
  lua_State *Co = R.Tasks[Index].Co;

  // A resume can start another one (Spawn, Execute or Chunk::Call from a native
  // callable), so the outer run's bookkeeping is saved and put back.
  const bool OuterRunning = R.HasRunning;
  const std::size_t OuterIndex = R.RunningIndex;
  const std::uint64_t OuterSteps = R.Steps;
  const bool OuterTripped = R.BudgetTripped;

  R.Steps = R.Settings.InstructionBudget;
  R.BudgetTripped = false;
  R.HasRunning = true;
  // Set per resume: a suspension is charged to whichever task is running.
  R.RunningIndex = Index;
  R.Tasks[Index].Running = true;
  // A Wake may have values for the call that parked this task.
  int Pushed = Arguments + R.Tasks[Index].StartArgs;
  R.Tasks[Index].StartArgs = 0;
  if (R.Tasks[Index].Elapsed) {
    R.Tasks[Index].Elapsed = false;
    lua_pushnumber(Co, R.Clock - R.Tasks[Index].Since);
    ++Pushed;
  }
  if (R.Tasks[Index].Resume) {
    const std::function<int(void *)> Make = std::move(R.Tasks[Index].Resume);
    R.Tasks[Index].Resume = nullptr;
    Pushed += Make(static_cast<void *>(Co));
  }
  const int Status = lua_resume(Co, R.L, Pushed);
  R.Tasks[Index].Running = false;

  const bool StoppedMidRun = R.Stop.load(std::memory_order_acquire);
  R.LastInterrupted = StoppedMidRun && Status != 0;
  if (R.BudgetTripped) {
    R.BudgetTripped = false;
    R.ClearStop();
  }

  R.HasRunning = OuterRunning;
  R.RunningIndex = OuterIndex;
  R.Steps = OuterSteps;
  R.BudgetTripped = OuterTripped;
  return Status;
}

bool PumpOnce(detail::Runtime &R, std::size_t Index, ErrorDiagnostic &Failure,
              int Arguments = 0) {
  // A task that is already inside a resume is not suspended, so it cannot be
  // resumed again from a nested pump.
  if (R.Tasks[Index].Dead || R.Tasks[Index].Running)
    return true;

  // The script may have resumed a coroutine of its own again, ahead of us.
  if (R.Tasks[Index].Adopted &&
      lua_costatus(R.L, R.Tasks[Index].Co) != LUA_COSUS)
    return false;

  // The task list can grow while the script runs, so nothing here may hold a
  // reference into it across the resume.
  lua_State *Co = R.Tasks[Index].Co;
  const int Status = ResumeTask(R, Index, Arguments);
  if (Status == 0)
    return false;

  if (Status == LUA_YIELD)
    return true;

  Failure = detail::MakeError(Co, R.LastInterrupted ? ErrorCategory::Interrupted
                                                    : ErrorCategory::Runtime);
  return false;
}

void ReportFailure(detail::Runtime &R, std::uint64_t Task,
                   ErrorDiagnostic Error) {
  if (!R.Settings.OnTaskError)
    return;
  try {
    R.Settings.OnTaskError(TaskFailure{Task, std::move(Error)});
  } catch (...) {
  }
}

void ReleaseTask(detail::Runtime &R, std::size_t Index) {
  detail::Task &Entry = R.Tasks[Index];
  if (Entry.Dead)
    return;
  if (Entry.ThreadRef != LUA_NOREF)
    luna::detail::Unpin(R.L, Entry.ThreadRef);
  detail::SetWaitKey(R, Entry, nullptr);
  Entry.Resume = nullptr;
  Entry.Dead = true;
  ++R.DeadTasks;
}

// Runs every live task that is due, in list order, and recomputes NextDue on
// the way. Skip is a task the caller runs itself (Execute's own chunk); Limit
// stops the walk at the tasks that existed when it began, as Tick has always
// done. A task that becomes due during the walk, ahead of where the walk has
// got to, still runs in it.
void PumpDue(detail::Runtime &R, std::size_t Limit, std::size_t Skip) {
  R.NextDue = std::numeric_limits<double>::infinity();
  for (std::size_t Index = 0; Index < Limit && Index < R.Tasks.size();
       ++Index) {
    if (R.Tasks[Index].Dead)
      continue;
    if (Index == Skip || R.Tasks[Index].Running ||
        R.Tasks[Index].Due > R.Clock) {
      detail::NoteDue(R, R.Tasks[Index].Due);
      continue;
    }

    ErrorDiagnostic Failure;
    if (!PumpOnce(R, Index, Failure)) {
      if (Failure.Category() != ErrorCategory::None)
        ReportFailure(R, R.Tasks[Index].Id, std::move(Failure));
      ReleaseTask(R, Index);
    } else if (!R.Tasks[Index].Dead) {
      detail::NoteDue(R, R.Tasks[Index].Due);
    }
  }
}

// Holds the scheduler's indices still: nothing may reclaim entries while a loop
// is walking them.
struct PumpScope {
  detail::Runtime &R;
  explicit PumpScope(detail::Runtime &InR) : R(InR) { ++R.PumpDepth; }
  ~PumpScope() { --R.PumpDepth; }
  PumpScope(const PumpScope &) = delete;
  PumpScope &operator=(const PumpScope &) = delete;
};

// Drops finished entries once they outnumber the live ones. Without it a host
// that only calls Execute grows the list forever, and each call walks all of
// it.
void CompactTasks(detail::Runtime &R) {
  if (R.PumpDepth != 0 || R.HasRunning || R.DeadTasks < 16 ||
      R.DeadTasks * 2 < R.Tasks.size())
    return;

  // In place: live entries move down, nothing is copied.
  std::erase_if(R.Tasks, [](const detail::Task &Entry) { return Entry.Dead; });
  R.DeadTasks = 0;
}

// Applies the wakes other threads posted, on this one.
void DrainInbox(detail::Runtime &R) {
  if (!R.InboxFull.exchange(false, std::memory_order_acq_rel))
    return;

  std::vector<std::pair<const void *, std::function<int(void *)>>> Taken;
  {
    std::lock_guard<std::mutex> Guard(R.InboxLock);
    Taken.swap(R.Inbox);
  }
  for (auto &Entry : Taken)
    R.Owner->Wake(Entry.first, std::move(Entry.second));
}

} // namespace

namespace detail {
std::uint64_t StartTaskWith(lua_State *VM, StartMode Mode, double Delay,
                            const TaskPreparer &Prepare) {
  Runtime *Core = RuntimeFromLua(VM);
  if (!Core || !Core->L)
    return 0;

  Runtime &R = *Core;
  CompactTasks(R);
  PumpScope Scope(R);
  lua_State *Co = nullptr;
  int ThreadRef = LUA_NOREF;
  int Count = 0;
  std::string Fault;
  if (!RunGuarded(
          R,
          [&] {
            Co = lua_newthread(R.L);
            ThreadRef = luna::detail::PinTop(R.L);
            Count = Prepare.Push(Co, Prepare.Context);
          },
          Fault)) {
    if (ThreadRef != LUA_NOREF)
      luna::detail::Unpin(R.L, ThreadRef);
    ReportFailure(R, 0, ErrorDiagnostic(ErrorCategory::Runtime, Fault));
    return 0;
  }

  Task Entry;
  Entry.Co = Co;
  Entry.ThreadRef = ThreadRef;
  Entry.Id = R.NextId++;
  Entry.Due = R.Clock + (Mode == StartMode::After && Delay > 0.0 ? Delay : 0.0);
  Entry.StartArgs = Count;
  const std::uint64_t Id = Entry.Id;
  const std::size_t Index = AddTask(R, std::move(Entry));
  if (Mode == StartMode::Now) {
    ErrorDiagnostic Failure;
    if (!PumpOnce(R, Index, Failure)) {
      if (Failure.Category() != ErrorCategory::None)
        ReportFailure(R, Id, std::move(Failure));
      ReleaseTask(R, Index);
    }
  }
  return Id;
}
} // namespace detail

ExecutionResult State::Execute(std::string_view Source, std::string_view Name) {
  if (!IsReady())
    return ExecutionResult(
        ErrorDiagnostic(ErrorCategory::Runtime, "the state is not ready"));

  detail::Runtime &R = *Core;
  if (R.Stop.load(std::memory_order_acquire)) {
    return ExecutionResult(
        ErrorDiagnostic(ErrorCategory::Interrupted, R.StopText()));
  }

  CompactTasks(R);
  PumpScope Scope(R);
  lua_State *Co = nullptr;
  int ThreadRef = LUA_NOREF;
  bool Compiled = false;
  std::string Error;
  std::string Fault;
  // Making the thread and compiling into it can run out of memory.
  if (!detail::RunGuarded(
          R,
          [&] {
            Co = lua_newthread(R.L);
            ThreadRef = luna::detail::PinTop(R.L);
            Compiled = detail::CompileInto(Co, Source, Name, Error);
          },
          Fault)) {
    if (ThreadRef != LUA_NOREF)
      luna::detail::Unpin(R.L, ThreadRef);
    return ExecutionResult(ErrorDiagnostic(ErrorCategory::Runtime, Fault));
  }
  if (!Compiled) {
    luna::detail::Unpin(R.L, ThreadRef);
    return ExecutionResult(
        detail::Diagnose(ErrorCategory::Compile, std::move(Error)));
  }

  detail::Task Entry;
  Entry.Co = Co;
  Entry.ThreadRef = ThreadRef;
  Entry.Id = R.NextId++;
  Entry.Due = R.Clock;
  const std::size_t Index = detail::AddTask(R, std::move(Entry));
  ErrorDiagnostic Failure;
  for (;;) {
    DrainInbox(R);
    // Nothing else is due before NextDue, so the walk is skipped until then.
    if (R.NextDue <= R.Clock)
      PumpDue(R, std::numeric_limits<std::size_t>::max(), Index);

    const bool Alive = PumpOnce(R, Index, Failure);
    if (Failure.Category() != ErrorCategory::None) {
      ReleaseTask(R, Index);
      return ExecutionResult(std::move(Failure));
    }
    if (!Alive) {
      ReleaseTask(R, Index);
      return ExecutionResult();
    }

    if (R.Tasks[Index].WaitKey != nullptr) {
      return ExecutionResult::Pending();
    }
    if (R.Tasks[Index].Due > R.Clock)
      R.Clock = R.Tasks[Index].Due;
  }
}

namespace detail {
namespace {
bool SplitPath(std::string_view Path, std::vector<std::string> &Parts) {
  std::size_t Start = 0;
  while (true) {
    const std::size_t Dot = Path.find('.', Start);
    const std::string_view Part =
        Path.substr(Start, Dot == std::string_view::npos ? Dot : Dot - Start);
    if (Part.empty())
      return false;
    Parts.emplace_back(Part);
    if (Dot == std::string_view::npos)
      return true;
    Start = Dot + 1;
  }
}

std::string JoinPath(const std::vector<std::string> &Parts,
                     std::size_t Count) {
  std::string Joined;
  for (std::size_t Index = 0; Index < Count; ++Index) {
    if (Index != 0)
      Joined += '.';
    Joined += Parts[Index];
  }
  return Joined;
}

// Leaves the value at the first Count segments on top of the stack; only the
// path's own last segment may be nil.
void WalkTo(lua_State *L, const std::vector<std::string> &Parts,
            std::size_t Count) {
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  for (std::size_t Index = 0; Index < Count; ++Index) {
    lua_getfield(L, -1, Parts[Index].c_str());
    lua_remove(L, -2);
    if (lua_isnil(L, -1) && Index + 1 < Parts.size())
      luaL_error(L, "'%s' is nil", JoinPath(Parts, Index + 1).c_str());
  }
}

Runtime *Prepare(State &Owner, std::string_view Path,
                 std::vector<std::string> &Parts, ErrorDiagnostic &Error) {
  Runtime *R = Owner.GetRuntime();
  if (!R || !R->L) {
    Error = ErrorDiagnostic(ErrorCategory::Runtime, "the state is not ready");
    return nullptr;
  }
  if (!SplitPath(Path, Parts)) {
    Error = ErrorDiagnostic(ErrorCategory::Runtime,
                            "'" + std::string(Path) + "' is not a valid path");
    return nullptr;
  }
  return R;
}
} // namespace

bool GlobalGet(State &Owner, std::string_view Path,
               const std::function<void(lua_State *, int)> &Read,
               ErrorDiagnostic &Error) {
  std::vector<std::string> Parts;
  Runtime *R = Prepare(Owner, Path, Parts, Error);
  if (!R)
    return false;

  std::string Fault;
  const bool Ok = RunGuarded(
      *R,
      [&] {
        WalkTo(R->L, Parts, Parts.size());
        Read(R->L, lua_gettop(R->L));
      },
      Fault);
  if (!Ok)
    Error = Diagnose(ErrorCategory::Runtime, std::move(Fault));
  return Ok;
}

bool GlobalSet(State &Owner, std::string_view Path,
               const std::function<int(lua_State *)> &Push,
               ErrorDiagnostic &Error) {
  std::vector<std::string> Parts;
  Runtime *R = Prepare(Owner, Path, Parts, Error);
  if (!R)
    return false;

  std::string Fault;
  const bool Ok = RunGuarded(
      *R,
      [&] {
        WalkTo(R->L, Parts, Parts.size() - 1);
        Push(R->L);
        lua_setfield(R->L, -2, Parts.back().c_str());
      },
      Fault);
  if (!Ok)
    Error = Diagnose(ErrorCategory::Runtime, std::move(Fault));
  return Ok;
}

bool GlobalCall(State &Owner, std::string_view Path,
                const std::function<int(lua_State *)> &PushArguments,
                int Results, const std::function<void(lua_State *, int)> &Read,
                ErrorDiagnostic &Error) {
  std::vector<std::string> Parts;
  Runtime *R = Prepare(Owner, Path, Parts, Error);
  if (!R)
    return false;
  if (R->Stop.load(std::memory_order_acquire)) {
    Error = ErrorDiagnostic(ErrorCategory::Interrupted, R->StopText());
    return false;
  }

  ErrorDiagnostic Raised;
  bool Failed = false;
  std::string Fault;
  const bool Ok = RunGuarded(
      *R,
      [&] {
        lua_State *L = R->L;
        WalkTo(L, Parts, Parts.size());
        if (lua_type(L, -1) != LUA_TFUNCTION)
          luaL_error(L, "'%s' is not a function", std::string(Path).c_str());

        lua_State *Co = lua_newthread(L);
        lua_pushvalue(L, -2);
        lua_xmove(L, Co, 1);
        lua_checkstack(Co, 64);
        const int Count = PushArguments(Co);
        if (lua_pcall(Co, Count, Results, 0) != 0) {
          const bool Stopped = R->Stop.load(std::memory_order_acquire);
          Raised = MakeError(Co, Stopped ? ErrorCategory::Interrupted
                                         : ErrorCategory::Runtime);
          Failed = true;
          return;
        }
        if (Results > 0)
          Read(Co, lua_gettop(Co));
      },
      Fault);
  if (!Ok) {
    Error = Diagnose(ErrorCategory::Runtime, std::move(Fault));
    return false;
  }
  if (Failed) {
    Error = std::move(Raised);
    return false;
  }
  return true;
}
} // namespace detail

ExecutionResult State::ExecuteFile(const std::filesystem::path &Path) {
  std::ifstream File(Path, std::ios::binary);
  if (!File)
    return ExecutionResult(ErrorDiagnostic(
        ErrorCategory::Compile, "cannot read '" + Path.generic_string() + "'"));
  std::ostringstream Text;
  Text << File.rdbuf();
  return Execute(Text.str(), Path.generic_string());
}

namespace detail {
namespace {
// require itself is Luau, so a module body runs as an ordinary call in the
// requiring task and may wait. The host side only finds and compiles source.
constexpr const char *kRequireSource = R"(
local load, pause, pcall, error, type, typeof, pack, running = ...
local cache, loading = {}, {}
return function(name)
  if type(name) ~= "string" then
    error("require expects a module name, got " .. typeof(name), 2)
  end
  local found = cache[name]
  if found ~= nil then
    return found
  end
  local current = running()
  while loading[name] ~= nil do
    if loading[name] == current then
      error("module '" .. name .. "' requires itself", 2)
    end
    -- Another task is running this module's body; wait for it to finish.
    pause()
    found = cache[name]
    if found ~= nil then
      return found
    end
  end
  local body = load(name)
  loading[name] = current
  local result = pack(pcall(body))
  loading[name] = nil
  if not result[1] then
    error(result[2], 0)
  end
  if result.n ~= 2 or result[2] == nil then
    error("module '" .. name .. "' must return exactly one value", 2)
  end
  cache[name] = result[2]
  return result[2]
end
)";

// load(name): the module's compiled body, or an error naming why there is none.
int LoadModule(lua_State *L) {
  size_t Length = 0;
  const char *Text = luaL_checklstring(L, 1, &Length);
  const std::string Name(Text, Length);
  Runtime *R = RuntimeFromLua(L);
  std::optional<std::string> Source;
  std::string Error;
  try {
    if (R && R->Modules)
      Source = R->Modules(Name);
  } catch (const std::exception &Thrown) {
    Error = "cannot load module '" + Name + "': " + Thrown.what();
  } catch (...) {
    Error = "cannot load module '" + Name + "'";
  }
  if (Error.empty() && !Source)
    Error = "module '" + Name + "' was not found";
  if (Error.empty() && !CompileInto(L, *Source, Name, Error))
    Error = Error.empty() ? "module '" + Name + "' did not compile" : Error;
  if (!Error.empty()) {
    luaL_error(L, "%s", Error.c_str());
    return 0;
  }
  return 1;
}

bool IsSafeModulePath(std::string_view Name) {
  if (Name.empty() || Name.find('\\') != std::string_view::npos ||
      Name.find(':') != std::string_view::npos || Name.front() == '/')
    return false;
  std::size_t Start = 0;
  while (Start <= Name.size()) {
    const std::size_t Slash = Name.find('/', Start);
    const std::string_view Segment =
        Name.substr(Start, Slash == std::string_view::npos ? std::string_view::npos
                                                           : Slash - Start);
    if (Segment.empty() || Segment == "..")
      return false;
    if (Slash == std::string_view::npos)
      break;
    Start = Slash + 1;
  }
  return true;
}
} // namespace
} // namespace detail

ModuleLoader DirectoryLoader(std::filesystem::path Root) {
  return [Root = std::move(Root)](
             std::string_view Name) -> std::optional<std::string> {
    while (Name.substr(0, 2) == "./")
      Name.remove_prefix(2);
    if (!detail::IsSafeModulePath(Name))
      return std::nullopt;
    const std::filesystem::path Base = Root / std::filesystem::path(Name);
    for (const std::filesystem::path &Candidate :
         {std::filesystem::path(Base).concat(".luau"),
          std::filesystem::path(Base).concat(".lua"), Base / "init.luau"}) {
      std::error_code Ignored;
      if (!std::filesystem::is_regular_file(Candidate, Ignored))
        continue;
      std::ifstream File(Candidate, std::ios::binary);
      if (!File)
        continue;
      return std::string(std::istreambuf_iterator<char>(File),
                         std::istreambuf_iterator<char>());
    }
    return std::nullopt;
  };
}

RegistrationResult State::SetModuleLoader(ModuleLoader Loader) {
  if (!IsReady())
    return RegistrationResult(
        ErrorDiagnostic(ErrorCategory::Registration, "the state is not ready"));

  detail::Runtime &R = *Core;
  R.Modules = std::move(Loader);
  if (R.RequireInstalled)
    return RegistrationResult();

  lua_State *L = R.L;
  const detail::Target Pause =
      detail::MakeCall([]() { luna::Suspend(0.0); }, "require");
  std::string Error;
  std::string Fault;
  const bool Ran = detail::RunGuarded(
      R,
      [&] {
        if (!detail::CompileInto(L, detail::kRequireSource, "luna.require",
                                 Error))
          return;
        lua_pushcfunction(L, &detail::LoadModule, "require.load");
        Pause.Push(L, Pause.Ctx.get());
        lua_getglobal(L, "pcall");
        lua_getglobal(L, "error");
        lua_getglobal(L, "type");
        lua_getglobal(L, "typeof");
        lua_getfield(L, LUA_GLOBALSINDEX, "table");
        lua_getfield(L, -1, "pack");
        lua_remove(L, -2);
        lua_getfield(L, LUA_GLOBALSINDEX, "coroutine");
        lua_getfield(L, -1, "running");
        lua_remove(L, -2);
        lua_call(L, 8, 1);
        // Written raw and around a sandbox, like any other registration.
        const bool Locked = lua_getreadonly(L, LUA_GLOBALSINDEX) != 0;
        lua_setreadonly(L, LUA_GLOBALSINDEX, 0);
        lua_setfield(L, LUA_GLOBALSINDEX, "require");
        lua_setreadonly(L, LUA_GLOBALSINDEX, Locked ? 1 : 0);
      },
      Fault);
  if (!Ran || !Error.empty())
    return RegistrationResult(ErrorDiagnostic(
        ErrorCategory::Registration,
        "cannot install require: " + (Error.empty() ? Fault : Error)));

  R.World.AddSymbol("require", SymbolKind::Function, 1, 1);
  R.RequireInstalled = true;
  return RegistrationResult();
}

Chunk State::Load(std::string_view Source, std::string_view Name) {
  if (!IsReady())
    return Chunk();

  detail::Runtime &R = *Core;
  auto State = std::make_shared<detail::ChunkState>();
  State->VM = R.L;
  State->R = &R;
  State->Life = R.Token;
  State->Name = std::string(Name);

  int ThreadRef = LUA_NOREF;
  int Function = LUA_NOREF;
  bool Compiled = false;
  std::string Error;
  std::string Fault;
  if (!detail::RunGuarded(
          R,
          [&] {
            lua_State *Co = lua_newthread(R.L);
            ThreadRef = luna::detail::PinTop(R.L);
            Compiled = detail::CompileInto(Co, Source, Name, Error);
            if (Compiled)
              Function = luna::detail::PinTop(Co);
          },
          Fault)) {
    if (ThreadRef != LUA_NOREF)
      luna::detail::Unpin(R.L, ThreadRef);
    if (Function != LUA_NOREF)
      luna::detail::Unpin(R.L, Function);
    State->Failure = ErrorDiagnostic(ErrorCategory::Runtime, Fault);
    Chunk Failed;
    Failed.Data = std::move(State);
    return Failed;
  }

  luna::detail::Unpin(R.L, ThreadRef);
  if (!Compiled) {
    // Kept so the failure is reported when the caller runs the chunk.
    State->Failure = detail::Diagnose(ErrorCategory::Compile, std::move(Error));
    Chunk Failed;
    Failed.Data = std::move(State);
    return Failed;
  }

  State->FunctionRef = Function;
  State->Compiled = true;
  Chunk Result;
  Result.Data = std::move(State);
  return Result;
}

std::uint64_t State::Spawn(std::string_view Source, std::string_view Name) {
  if (!IsReady())
    return 0;

  detail::Runtime &R = *Core;
  CompactTasks(R);
  PumpScope Scope(R);
  lua_State *Co = nullptr;
  int ThreadRef = LUA_NOREF;
  bool Compiled = false;
  std::string Error;
  std::string Fault;
  if (!detail::RunGuarded(
          R,
          [&] {
            Co = lua_newthread(R.L);
            ThreadRef = luna::detail::PinTop(R.L);
            Compiled = detail::CompileInto(Co, Source, Name, Error);
          },
          Fault)) {
    if (ThreadRef != LUA_NOREF)
      luna::detail::Unpin(R.L, ThreadRef);
    ReportFailure(R, 0, ErrorDiagnostic(ErrorCategory::Runtime, Fault));
    return 0;
  }
  if (!Compiled) {
    luna::detail::Unpin(R.L, ThreadRef);
    ReportFailure(R, 0,
                  detail::Diagnose(ErrorCategory::Compile, std::move(Error)));
    return 0;
  }

  detail::Task Entry;
  Entry.Co = Co;
  Entry.ThreadRef = ThreadRef;
  Entry.Id = R.NextId++;
  Entry.Due = R.Clock;
  const std::uint64_t Id = Entry.Id;
  const std::size_t Index = detail::AddTask(R, std::move(Entry));
  ErrorDiagnostic Failure;
  if (!PumpOnce(R, Index, Failure)) {
    if (Failure.Category() != ErrorCategory::None)
      ReportFailure(R, Id, std::move(Failure));
    ReleaseTask(R, Index);
  }

  return Id;
}

void State::Tick(double DeltaSeconds) {
  if (!IsReady())
    return;

  detail::Runtime &R = *Core;
  if (DeltaSeconds > 0.0)
    R.Clock += DeltaSeconds;

  DrainInbox(R);
  // Nothing is due before NextDue, so a tick ahead of it has nothing to run.
  if (R.NextDue <= R.Clock) {
    PumpScope Scope(R);
    PumpDue(R, R.Tasks.size(), std::numeric_limits<std::size_t>::max());
  }

  CompactTasks(R);
}

bool State::Cancel(std::uint64_t Handle) {
  if (!IsReady())
    return false;

  detail::Runtime &R = *Core;
  const auto Found =
      std::lower_bound(R.Tasks.begin(), R.Tasks.end(), Handle,
                       [](const detail::Task &Entry, std::uint64_t Id) {
                         return Entry.Id < Id;
                       });
  if (Found == R.Tasks.end() || Found->Id != Handle || Found->Dead)
    return false;
  ReleaseTask(R, static_cast<std::size_t>(Found - R.Tasks.begin()));
  return true;
}

std::uint32_t State::PendingTasks() const noexcept {
  if (!Core)
    return 0;
  return static_cast<std::uint32_t>(Core->Tasks.size() - Core->DeadTasks);
}

std::size_t State::TaskSlots() const noexcept {
  return Core ? Core->Tasks.size() : 0;
}

namespace {
// Luau documents setting the interrupt callback from another thread as the way
// to stop a running chunk, and the VM reads it with a plain load, so the store
// is a deliberate race on one aligned pointer. It is kept out of ThreadSanitizer
// here, and only here, so the rest of RequestInterrupt stays checked.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize("thread")))
#endif
void ArmInterrupt(lua_State *L) {
  lua_callbacks(L)->interrupt = &detail::InterruptHook;
}
} // namespace

void State::RequestInterrupt(std::string Reason) {
  if (!Core)
    return;
  Core->RequestStop(std::move(Reason));
  // Takes effect at the next safepoint.
  if (Core->L)
    ArmInterrupt(Core->L);
}

void State::ClearInterrupt() noexcept {
  if (!Core)
    return;
  Core->ClearStop();
}

bool State::IsInterruptPending() const noexcept {
  return Core && Core->Stop.load(std::memory_order_acquire);
}

void State::Suspend(double DelaySeconds) {
  SuspendCurrentChunk(nullptr, DelaySeconds);
}

void State::Wait(const void *Key) {
  SuspendCurrentChunkUntil(nullptr, Key);
}

void State::Wake(const void *Key) {
  Wake(Key, nullptr);
}

void State::PostWake(const void *Key, std::function<int(void *)> Values) {
  if (!Core || !Key)
    return;
  {
    std::lock_guard<std::mutex> Guard(Core->InboxLock);
    Core->Inbox.emplace_back(Key, std::move(Values));
  }
  Core->InboxFull.store(true, std::memory_order_release);
}

void State::Wake(const void *Key, std::function<int(void *)> Values) {
  if (!Core || !Key)
    return;
  detail::Runtime &R = *Core;
  const auto Counted = R.WaitCounts.find(Key);
  if (Counted == R.WaitCounts.end())
    return;
  std::size_t Left = Counted->second;
  for (detail::Task &Entry : R.Tasks) {
    if (Entry.Dead || Entry.WaitKey != Key)
      continue;
    detail::SetWaitKey(R, Entry, nullptr);
    Entry.Due = R.Clock;
    detail::NoteDue(R, Entry.Due);
    Entry.Resume = Values;
    if (--Left == 0)
      break;
  }
}

bool State::HasWaiters(const void *Key) const noexcept {
  return Core && Key && Core->WaitCounts.count(Key) != 0;
}

void SuspendMeasured(double DelaySeconds) {
  SuspendCurrentChunk(nullptr, DelaySeconds);
  detail::SuspensionElapsed = true;
}

void Suspend(double DelaySeconds) {
  SuspendCurrentChunk(nullptr, DelaySeconds);
}

void WaitForSignal(const void *Key) {
  SuspendCurrentChunkUntil(nullptr, Key);
}

SymbolRange State::Symbols() const {
  if (!Core)
    return SymbolRange();
  const auto List = Core->World.Snapshot();
  return SymbolRange(List, List->data(), List->size());
}

ReflectionSnapshot State::Reflection() const {
  if (!Core)
    return ReflectionSnapshot();
  return ReflectionSnapshot(Core->World.Snapshot());
}

const ErrorDiagnostic *Chunk::Diagnostic() const noexcept {
  return Data && !Data->Compiled ? &Data->Failure : nullptr;
}

namespace detail {
bool PushChunkFunction(lua_State *L, const Chunk &Loaded) {
  const auto &Data = Loaded.Data;
  if (!Data || !Data->Compiled || !Data->Life ||
      !Data->Life->Alive.load(std::memory_order_acquire))
    return false;
  lua_rawgeti(L, LUA_REGISTRYINDEX, Data->FunctionRef);
  return true;
}
} // namespace detail

bool Chunk::IsValid() const noexcept {
  return Data && Data->Compiled;
}

std::string_view Chunk::Name() const noexcept {
  return Data ? std::string_view(Data->Name) : std::string_view();
}

ExecutionResult Chunk::Call() const {
  static const ValuePack Empty;
  return Call(Empty);
}

ExecutionResult Chunk::Call(const ValuePack &Arguments) const {
  if (!Data)
    return ExecutionResult(
        ErrorDiagnostic(ErrorCategory::Runtime, "the chunk is not loaded"));
  if (!Data->R || !Data->VM ||
      (Data->Life && !Data->Life->Alive.load(std::memory_order_acquire)))
    return ExecutionResult(
        ErrorDiagnostic(ErrorCategory::Runtime, "the owning state is gone"));
  if (!Data->Compiled)
    return ExecutionResult(Data->Failure);

  detail::Runtime &R = *Data->R;
  if (R.Stop.load(std::memory_order_acquire))
    return ExecutionResult(
        ErrorDiagnostic(ErrorCategory::Interrupted, R.StopText()));

  CompactTasks(R);
  PumpScope Scope(R);
  lua_State *Co = nullptr;
  int ThreadRef = LUA_NOREF;
  int Pushed = 0;
  std::string Fault;
  // Making the thread and pushing the arguments can run out of memory, and an
  // argument can be an instance whose class was never registered.
  if (!detail::RunGuarded(
          R,
          [&] {
            Co = lua_newthread(R.L);
            ThreadRef = luna::detail::PinTop(R.L);
            lua_rawgeti(Co, LUA_REGISTRYINDEX, Data->FunctionRef);
            for (const OwnedValue &Value : Arguments.Values())
              Pushed += detail::PushOwnedValue(Co, Value);
          },
          Fault)) {
    if (ThreadRef != LUA_NOREF)
      luna::detail::Unpin(R.L, ThreadRef);
    return ExecutionResult(ErrorDiagnostic(ErrorCategory::Runtime, Fault));
  }

  detail::Task Entry;
  Entry.Co = Co;
  Entry.ThreadRef = ThreadRef;
  Entry.Id = R.NextId++;
  Entry.Due = R.Clock;
  const std::size_t Index = detail::AddTask(R, std::move(Entry));

  // The same path Execute and Spawn use. A chunk that yields stays in the task
  // list and carries on from Tick; only a finished or failed one is released.
  ErrorDiagnostic Failure;
  const bool Alive = PumpOnce(R, Index, Failure, Pushed);
  if (Failure.Category() != ErrorCategory::None) {
    ReleaseTask(R, Index);
    return ExecutionResult(std::move(Failure));
  }
  if (!Alive)
    ReleaseTask(R, Index);
  return ExecutionResult();
}
} // namespace luna
