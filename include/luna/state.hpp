#pragma once

// The VM, its scheduler and its limits.

#include <luna/bound.hpp>
#include <luna/fwd.hpp>
#include <luna/stats.hpp>
#include <luna/value.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace luna {
class Debugger;
class TaskHandle;

namespace detail {
class Model;
struct Runtime;
struct ChunkState;
struct TaskRecord;
struct WatchState;
bool PushChunkFunction(lua_State *L, const Chunk &Loaded);

bool GlobalGet(State &Owner, std::string_view Path,
               const std::function<void(lua_State *, int)> &Read,
               ErrorDiagnostic &Error);
bool GlobalSet(State &Owner, std::string_view Path,
               const std::function<int(lua_State *)> &Push,
               ErrorDiagnostic &Error);
bool GlobalCall(State &Owner, std::string_view Path,
                const std::function<int(lua_State *)> &PushArguments,
                int Results, const std::function<void(lua_State *, int)> &Read,
                ErrorDiagnostic &Error);

template <class T>
using CallArgument =
    std::conditional_t<std::is_convertible_v<const T &, std::string_view>,
                       std::string_view, std::decay_t<T>>;
} // namespace detail

template <class T> class Outcome {
public:
  explicit Outcome(T Produced) : Data(std::move(Produced)) {}
  explicit Outcome(ErrorDiagnostic Failed) : Failure(std::move(Failed)) {}

  [[nodiscard]] bool IsSuccess() const noexcept { return Data.has_value(); }
  [[nodiscard]] explicit operator bool() const noexcept { return IsSuccess(); }
  [[nodiscard]] const ErrorDiagnostic *Diagnostic() const noexcept {
    return Data ? nullptr : &Failure;
  }
  // The failure as "chunk:line: message", or empty on success.
  [[nodiscard]] std::string Message() const {
    return Data ? std::string() : Failure.Where();
  }

  [[nodiscard]] const T &Value() const & noexcept { return *Data; }
  [[nodiscard]] T Value() && { return std::move(*Data); }
  template <class U> [[nodiscard]] T ValueOr(U &&Fallback) const & {
    return Data ? *Data : static_cast<T>(std::forward<U>(Fallback));
  }

private:
  std::optional<T> Data;
  ErrorDiagnostic Failure;
};

template <> class Outcome<void> {
public:
  Outcome() = default;
  explicit Outcome(ErrorDiagnostic Failed) : Failure(std::move(Failed)) {}

  [[nodiscard]] bool IsSuccess() const noexcept {
    return Failure.Category() == ErrorCategory::None;
  }
  [[nodiscard]] explicit operator bool() const noexcept { return IsSuccess(); }
  [[nodiscard]] const ErrorDiagnostic *Diagnostic() const noexcept {
    return IsSuccess() ? nullptr : &Failure;
  }
  // The failure as "chunk:line: message", or empty on success.
  [[nodiscard]] std::string Message() const {
    return IsSuccess() ? std::string() : Failure.Where();
  }

private:
  ErrorDiagnostic Failure;
};

// A task that failed somewhere nobody is waiting for its result: a Spawn, a
// task resumed by Tick, or one Execute pumped on the way. Task is 0 when the
// source did not compile, because no task was made.
struct TaskFailure {
  std::uint64_t Task = 0;
  ErrorDiagnostic Error;
};

struct StateOptions {
  // Safepoints (loop iterations and calls) a task may use per resume; 0 is no
  // limit.
  std::uint64_t InstructionBudget = 0;
  std::size_t MemoryLimitBytes = 0;
  bool StripUnsafeLibs = false;

  // Reading a member a class does not have raises "X is not a valid member of
  // Y" instead of returning nil, so a misspelt name is caught where it is
  // written.
  bool StrictMembers = false;

  // Locks the globals against scripts from the start, as State::Sandbox does,
  // but keeps registration working: each commit unlocks what it writes and
  // locks everything again when it is done. A chunk loaded before a commit
  // that replaced a global (an added overload) keeps the old value.
  bool Sandbox = false;

  // Globals a script sets go to a table of their own, which reads through to
  // the real globals, instead of into the globals the host registered in.
  // Reset() starts a fresh one, so scripts after it see none of them. A Chunk
  // loaded before a Reset keeps the table it was loaded with.
  bool IsolateGlobals = false;

  // Called on the thread that is pumping the scheduler. It may call back into
  // the State; an exception it throws is swallowed.
  std::function<void(const TaskFailure &)> OnTaskError;

  // Limits for the whole scheduler. Zero leaves the old behaviour unchanged.
  std::size_t MaxPendingTasks = 0;
  // Only the due tasks Tick resumes; immediate Spawn and Execute run as before.
  std::size_t MaxResumesPerTick = 0;
  // Limits one synchronous Execute, Chunk::Call or ReloadModule.
  // Zero disables the limit.
  std::size_t MaxSynchronousResumes = 10000;
  // Host-side OwnedValue conversions, independent of the VM memory limit.
  // Zero disables either limit.
  std::size_t MaxConversionBytes = 64u << 20;
  std::size_t MaxConversionValues = 65536;
  // A cycle or depth cutoff becomes an error rather than an empty table.
  bool StrictValueConversion = false;
  // Optional bounds for module loading. Zero disables the limit.
  std::size_t MaxModuleSourceBytes = 0;
  std::size_t MaxLoadedModules = 0;
};

// Returns the source of the module a script asked for with require(Name), or
// nothing when there is no such module. Name is exactly what the script passed.
// An exception it throws becomes the script's error.
using ModuleLoader =
    std::function<std::optional<std::string>(std::string_view Name)>;

// A loader that reads modules from files under Root. require("ui/menu") tries
// Root/ui/menu.luau, Root/ui/menu.lua and Root/ui/menu/init.luau, in that
// order. A leading "./" is ignored; an absolute path, a backslash or a ".."
// segment finds nothing, so a script cannot read outside Root.
[[nodiscard]] ModuleLoader
DirectoryLoader(std::filesystem::path Root,
                std::size_t MaxSourceBytes = 8u << 20);

// Turns what a script passes to require into a module, in two steps. Resolve
// maps the name, asked from the chunk named From (the requiring module's key,
// or a script's chunk name), to the module's key: its canonical name, which
// the cache, ReloadModule and errors use, and which becomes the module's chunk
// name. Load gives a key's source. Each returns nothing when there is no such
// module; an exception either throws becomes the script's error.
struct ModuleResolver {
  std::function<std::optional<std::string>(std::string_view Name,
                                           std::string_view From)>
      Resolve;
  std::function<std::optional<std::string>(std::string_view Key)> Load;
};

// Modules under Root, with paths a script writes the way Luau's require does:
//   "./sibling", "../parent/thing"  relative to the requiring module
//                                   (a module from init.luau is its folder)
//   "@name/rest"                    under Aliases[name], a path in Root
//   "ui/menu"                       under Root
// A key is the module's path under Root without its extension, and it names
// Root/<key>.luau, Root/<key>.lua or Root/<key>/init.luau. No name reaches
// outside Root.
[[nodiscard]] ModuleResolver
DirectoryResolver(std::filesystem::path Root,
                  std::map<std::string, std::string> Aliases = {},
                  std::size_t MaxSourceBytes = 8u << 20);

// Modules held in memory, by key, with names resolved as DirectoryResolver
// does.
[[nodiscard]] ModuleResolver
MapResolver(std::map<std::string, std::string> Sources);

// Asks each resolver in turn; the first that resolves a name wins, and a key
// loads from the first that has it.
[[nodiscard]] ModuleResolver ChainResolvers(std::vector<ModuleResolver> Chain);

// A DirectoryLoader that remembers which file each module came from, so the
// host can ask which modules changed on disk and reload them:
//
//   for (const std::string &Name : Watcher.Changed())
//     (void)State.ReloadModule(Name);
//
// Copies share what they remember.
class ModuleWatcher {
public:
  explicit ModuleWatcher(std::filesystem::path Root,
                         std::size_t MaxSourceBytes = 8u << 20);
  [[nodiscard]] ModuleLoader Loader() const;
  // A DirectoryResolver over the same folder, for SetModuleResolver.
  [[nodiscard]] ModuleResolver
  Resolver(std::map<std::string, std::string> Aliases = {}) const;
  // Modules loaded through Loader() whose file has been written since, in name
  // order. Loading a module again (a reload) records the new time.
  [[nodiscard]] std::vector<std::string> Changed() const;

private:
  std::shared_ptr<detail::WatchState> Data;
};

enum class ReloadMode : std::uint8_t {
  // A module that returned a table keeps that table, and its fields are
  // replaced by the new body's: code holding the table sees the new functions.
  // Any other value, or a frozen table, is replaced as with Replace.
  Patch,
  // Later requires return the new value; code holding the old one keeps it.
  Replace,
};

// Limits for one script: the task it runs as and, with Inherit, every task it
// starts. A limit of 0 is none. A task that goes over one fails with
// ErrorCategory::Interrupted and a message naming the budget.
struct TaskBudget {
  // Safepoints (loop iterations and calls) per resume, and over the task's
  // life.
  std::uint64_t InstructionsPerResume = 0;
  std::uint64_t Instructions = 0;
  // Bytes allocated while the task runs and still alive. Checked at
  // safepoints, so StateOptions::MemoryLimitBytes stays the hard ceiling.
  std::size_t MemoryBytes = 0;
  // Wall time per resume.
  std::chrono::microseconds TimePerResume{0};
  // Tasks the script starts (task.spawn, coroutines it makes) share this
  // budget.
  bool Inherit = true;
};

// What a budgeted task has used. Instructions and Time cover every task
// sharing the budget.
struct TaskUsage {
  std::uint64_t Instructions = 0;
  std::size_t MemoryBytes = 0;
  std::uint64_t Resumes = 0;
  std::chrono::nanoseconds Time{0};
};

enum class TaskStatus : std::uint8_t {
  Running,
  Succeeded,
  Failed,
  // Cancelled, or dropped without finishing (an adopted coroutine the script
  // took back).
  Cancelled,
};

// The host's view of one task: whether it finished, how, and what its function
// returned. Copies share one record. Read it on the state's thread, or once
// IsDone() is true.
class TaskHandle {
public:
  TaskHandle() = default;
  [[nodiscard]] bool IsValid() const noexcept { return Record != nullptr; }
  [[nodiscard]] std::uint64_t Id() const noexcept;
  [[nodiscard]] TaskStatus Status() const noexcept;
  [[nodiscard]] bool IsDone() const noexcept {
    return Status() != TaskStatus::Running;
  }
  [[nodiscard]] const ErrorDiagnostic *Error() const noexcept;
  [[nodiscard]] const ValuePack &Results() const noexcept;
  // Called on the state's thread when the task ends, or at once if it has.
  void OnDone(std::function<void(const TaskHandle &)> Callback) const;
  bool Cancel() const;

private:
  explicit TaskHandle(std::shared_ptr<detail::TaskRecord> Shared)
      : Record(std::move(Shared)) {}
  std::shared_ptr<detail::TaskRecord> Record;
  friend class State;
  friend class Chunk;
  friend struct detail::TaskRecord;
};

class ReflectionSnapshot {
public:
  ReflectionSnapshot() = default;
  [[nodiscard]] bool IsValid() const noexcept { return List != nullptr; }
  [[nodiscard]] std::size_t Size() const noexcept {
    return List ? List->size() : 0;
  }
  [[nodiscard]] SymbolRange Symbols() const noexcept {
    if (!List)
      return SymbolRange();
    return SymbolRange(List, List->data(), List->size());
  }

private:
  explicit ReflectionSnapshot(std::shared_ptr<const std::vector<Symbol>> Data)
      : List(std::move(Data)) {}

  std::shared_ptr<const std::vector<Symbol>> List;
  friend class State;
};

class Chunk {
public:
  Chunk() = default;
  // False when the source did not compile; Call() then reports that failure.
  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] std::string_view Name() const noexcept;
  // The compile error, or null when the chunk compiled.
  [[nodiscard]] const ErrorDiagnostic *Diagnostic() const noexcept;

  // Runs the chunk until it finishes or first yields. A chunk that yields stays
  // in the task list and carries on from State::Tick; Call returns success for
  // it.
  [[nodiscard]] ExecutionResult Call() const;
  [[nodiscard]] ExecutionResult Call(const ValuePack &Arguments) const;
  // Like Call, and the handle reports how the run ends and what it returned.
  [[nodiscard]] TaskHandle Start(const ValuePack &Arguments = ValuePack()) const;
  [[nodiscard]] TaskHandle Start(const ValuePack &Arguments,
                                 const TaskBudget &Budget) const;

private:
  ExecutionResult Run(const ValuePack &Arguments,
                      const std::shared_ptr<detail::TaskRecord> &Record,
                      const TaskBudget *Budget = nullptr) const;
  std::shared_ptr<detail::ChunkState> Data;
  friend class State;
  friend bool detail::PushChunkFunction(lua_State *, const Chunk &);
};

namespace detail {
// A callable that returns a Chunk hands the script the compiled function, which
// it then calls in its own task, so `wait` works inside it.
template <> struct CustomCodec<Chunk, void> {
  static constexpr bool Enabled = true;
  static bool Read(lua_State *, int, Chunk &, ArgError &Error) {
    Error.Set("a chunk cannot be read from a script");
    return false;
  }
  static bool Accepts(lua_State *, int) { return false; }
  static int Write(lua_State *L, const Chunk &Loaded) {
    if (!PushChunkFunction(L, Loaded))
      throw MarshalError("the chunk did not compile");
    return 1;
  }
  static void Describe(std::string &Out) { Out += "(...any) -> ...any"; }
};
} // namespace detail

class State {
public:
  State();
  explicit State(StateOptions Options);
  ~State();
  State(const State &) = delete;
  State &operator=(const State &) = delete;
  State(State &&) noexcept;
  State &operator=(State &&) noexcept;
  [[nodiscard]] bool IsReady() const noexcept;
  [[nodiscard]] BindingRegistry Bindings();
  [[nodiscard]] std::size_t MemoryUsed() const noexcept;
  [[nodiscard]] const StateOptions &Options() const noexcept;
  // Locks the globals against scripts. Register everything first: a commit
  // after this is refused. StateOptions::Sandbox locks them without that limit.
  void Sandbox();
  // Puts the state back as it was once its bindings were registered: every
  // task cancelled, posted wakes dropped, the module cache cleared, the clock
  // at 0, call statistics zeroed, the profiler stopped and the debugger
  // detached, then a full collection. With IsolateGlobals, the globals scripts
  // set are gone too; without it they stay. False, and nothing done, while a
  // script is running. Also false if the reset could not be completed.
  bool Reset();
  // Refuses every later commit, SetModuleLoader and SetModuleResolver, so the
  // bindings stay what they are. A StatePool locks its states.
  void LockConfiguration() noexcept;
  // Name is what errors and tracebacks call the chunk ("luna" when empty).
  [[nodiscard]] ExecutionResult Execute(std::string_view Source,
                                        std::string_view Name = "");
  [[nodiscard]] ExecutionResult Execute(std::string_view Source,
                                        std::string_view Name,
                                        const TaskBudget &Budget);
  // Reads the file and runs it like Execute, named by its path.
  [[nodiscard]] ExecutionResult ExecuteFile(const std::filesystem::path &Path);
  // Installs the global require. Each module runs once, in the task of the
  // first script that requires it (so it may wait), and every later require
  // returns the value it returned. A module must return exactly one value, and
  // a module that requires itself, directly or not, is an error. Calling this
  // again replaces the loader and keeps the modules already loaded.
  RegistrationResult SetModuleLoader(ModuleLoader Loader);
  // Installs require like SetModuleLoader, with names resolved to keys first,
  // so "./util" from two modules can be two modules, and two spellings of one
  // module share its cache entry. Replaces a loader set before.
  RegistrationResult SetModuleResolver(ModuleResolver Resolver);
  // Runs a loaded module's body again, through the loader, and updates what
  // require returns; see ReloadMode for what happens to the old value. Driven
  // like Execute: a body that waits advances the clock. On failure the module
  // keeps its old value.
  [[nodiscard]] ExecutionResult
  ReloadModule(std::string_view Name, ReloadMode Mode = ReloadMode::Patch);
  // Forgets a loaded module, so the next require runs it again. False if it was
  // not loaded.
  bool UnloadModule(std::string_view Name);
  [[nodiscard]] std::vector<std::string> LoadedModules() const;
  [[nodiscard]] Chunk Load(std::string_view Source, std::string_view Name = "");

  template <class T> [[nodiscard]] Outcome<T> Get(std::string_view Path);
  template <class T>
  [[nodiscard]] Outcome<void> Set(std::string_view Path, const T &Value);
  template <class R = void, class... A>
  [[nodiscard]] Outcome<R> Call(std::string_view Path, const A &...Arguments);

  // Starts source as a task and returns at its first suspension. Returns 0 when
  // it does not compile; every failure, that one included, goes to OnTaskError.
  [[nodiscard]] std::uint64_t Spawn(std::string_view Source,
                                    std::string_view Name = "");
  // Like Spawn, and the handle reports how the task ends and what it returned.
  // A source that does not compile gives a handle that has Failed.
  [[nodiscard]] TaskHandle SpawnTask(std::string_view Source,
                                     std::string_view Name = "");
  [[nodiscard]] TaskHandle SpawnTask(std::string_view Source,
                                     std::string_view Name,
                                     const TaskBudget &Budget);
  // Gives a running task a budget, from its next resume. False when no such
  // task is alive, or every memory category is taken (a memory budget needs
  // one of Luau's 255).
  bool SetTaskBudget(std::uint64_t Handle, const TaskBudget &Budget);
  // What a budgeted task has used; nothing for a task without a budget.
  [[nodiscard]] std::optional<TaskUsage> UsageOf(std::uint64_t Handle) const;
  // A handle for a task that is already running, whichever way it started
  // (Spawn, Delegate::Defer, task.spawn). Invalid when no such task is alive.
  [[nodiscard]] TaskHandle Track(std::uint64_t Handle);
  // Runs the scheduler until the task ends, advancing the clock as Execute
  // does. A task parked on a wake (a promise, a signal) waits up to Timeout of
  // real time for another thread to post one; still parked then, the result
  // is pending.
  ExecutionResult Await(const TaskHandle &Task,
                        std::chrono::milliseconds Timeout =
                            std::chrono::milliseconds(0));
  void Tick(double DeltaSeconds);
  bool Cancel(std::uint64_t Handle);
  [[nodiscard]] std::uint32_t PendingTasks() const noexcept;
  // Entries the scheduler holds, finished ones not yet reclaimed included. A
  // diagnostic: it stays small however many chunks have run.
  [[nodiscard]] std::size_t TaskSlots() const noexcept;
  // Safe from any thread. The running chunk stops at its next safepoint, and
  // the request stays pending until ClearInterrupt().
  void RequestInterrupt(std::string Reason);
  void ClearInterrupt() noexcept;
  [[nodiscard]] bool IsInterruptPending() const noexcept;
  [[nodiscard]] SymbolRange Symbols() const;
  [[nodiscard]] ReflectionSnapshot Reflection() const;

  // A .d.luau body for the registered symbols: an extern type per class and a
  // typed declaration per global.
  [[nodiscard]] std::string Definitions() const;

  [[nodiscard]] RuntimeStatistics Statistics() const;
  std::size_t CollectGarbage();
  // Counts calls into every bound callable, those registered later included,
  // until DisableCallStatistics. Off, a call costs nothing extra.
  void EnableCallStatistics(CallStatisticsOptions Options = {});
  void DisableCallStatistics();
  [[nodiscard]] std::vector<CallStatistic> CallStatistics() const;
  void ResetCallStatistics();
  // Samples the running script's stack every Interval until StopProfiler.
  // False if it is already running.
  bool StartProfiler(ProfilerOptions Options = {});
  ProfileReport StopProfiler();
  [[nodiscard]] bool IsProfiling() const noexcept;
  // The debugger for this state; made on first use. Breakpoints apply to
  // chunks loaded after that.
  [[nodiscard]] Debugger Debug();
  void Suspend(double DelaySeconds);
  void Wait(const void *Key);
  // Resumes the tasks parked on Key at the next Tick. Values, when given,
  // pushes what each one resumes with (what the call that parked it returns).
  void Wake(const void *Key);
  void Wake(const void *Key, std::function<int(void *)> Values);
  [[nodiscard]] bool HasWaiters(const void *Key) const noexcept;
  // Like Wake, and safe from any thread. It takes effect on the state's thread,
  // at its next Tick, so work finished elsewhere can resume a parked task.
  void PostWake(const void *Key, std::function<int(void *)> Values = nullptr);
  // Lets host objects (a Signal) tell if this State is still there.
  [[nodiscard]] std::shared_ptr<detail::Liveness> Life() const noexcept;
  [[nodiscard]] detail::Runtime *GetRuntime() noexcept;

private:
  std::uint64_t SpawnWith(std::string_view Source, std::string_view Name,
                          const std::shared_ptr<detail::TaskRecord> &Record,
                          const TaskBudget *Budget = nullptr);
  ExecutionResult ExecuteWith(std::string_view Source, std::string_view Name,
                              const TaskBudget *Budget);
  RegistrationResult InstallRequire();
  friend class BindingRegistry;
  friend class Chunk;
  friend struct detail::Runtime;
  std::unique_ptr<detail::Runtime> Core;
};

template <class T> Outcome<T> State::Get(std::string_view Path) {
  static_assert(!std::is_reference_v<T>, "luna: Get returns a value");
  std::optional<T> Found;
  ErrorDiagnostic Error;
  const bool Ok = detail::GlobalGet(
      *this, Path,
      [&Found](lua_State *L, int Index) {
        detail::SlotType<T> Slot{};
        detail::ArgError Problem;
        if (!detail::ReadValue<T>(L, Index, Slot,
                                  detail::ElementClassId<T>(L), Problem))
          throw detail::MarshalError(Problem.Text);
        Found.emplace(std::move(Slot));
      },
      Error);
  if (!Ok)
    return Outcome<T>(std::move(Error));
  return Outcome<T>(std::move(*Found));
}

template <class T>
Outcome<void> State::Set(std::string_view Path, const T &Value) {
  ErrorDiagnostic Error;
  const bool Ok = detail::GlobalSet(
      *this, Path,
      [&Value](lua_State *L) {
        if (detail::WriteValue(L, Value, NoType) != 1)
          throw detail::MarshalError("the value does not become one value");
        return 1;
      },
      Error);
  return Ok ? Outcome<void>() : Outcome<void>(std::move(Error));
}

template <class R, class... A>
Outcome<R> State::Call(std::string_view Path, const A &...Arguments) {
  static_assert(!std::is_reference_v<R>, "luna: Call returns a value");
  std::optional<std::conditional_t<std::is_void_v<R>, int, R>> Found;
  ErrorDiagnostic Error;
  const bool Ok = detail::GlobalCall(
      *this, Path,
      [&Arguments...](lua_State *L) {
        int Pushed = 0;
        ((Pushed += detail::WriteValue(
              L, static_cast<detail::CallArgument<A>>(Arguments), NoType)),
         ...);
        return Pushed;
      },
      std::is_void_v<R> ? 0 : 1,
      [&Found](lua_State *L, int Index) {
        if constexpr (!std::is_void_v<R>) {
          detail::SlotType<R> Slot{};
          detail::ArgError Problem;
          if (!detail::ReadValue<R>(L, Index, Slot,
                                    detail::ElementClassId<R>(L), Problem))
            throw detail::MarshalError("the return value: " + Problem.Text);
          Found.emplace(std::move(Slot));
        }
      },
      Error);
  if constexpr (std::is_void_v<R>)
    return Ok ? Outcome<void>() : Outcome<void>(std::move(Error));
  else
    return Ok ? Outcome<R>(std::move(*Found)) : Outcome<R>(std::move(Error));
}

State *StateFromVM(void *VM) noexcept;

namespace detail {
// The State a runtime belongs to; follows the State through a move.
State *OwnerOf(Runtime *Core) noexcept;
} // namespace detail

// Emits a .d.luau body for a snapshot: one declaration per name and per group.
std::string GenerateDefinitions(const ReflectionSnapshot &Snapshot);

bool SuspendCurrentChunk(void *VM, double DelaySeconds);

bool SuspendCurrentChunkUntil(void *VM, const void *Key);

void Suspend(double DelaySeconds = 0.0);

// Like Suspend, but the call returns the seconds that actually passed.
void SuspendMeasured(double DelaySeconds);

// Registers task.spawn, task.defer, task.delay, task.cancel and task.wait. With
// GlobalAliases it also registers wait, spawn and delay.
RegistrationResult RegisterTaskLibrary(BindingRegistry Registry,
                                       bool GlobalAliases = true);
} // namespace luna
