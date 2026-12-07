#pragma once

// Per-state runtime: the VM, the allocator accounting and the task list.

#include "model.hpp"

#include <luna/state.hpp>

#include <cstdlib>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace luna {
namespace detail {
struct TaskRecord;
struct StatsCore;
struct ProfilerCore;
struct DebugCore;

// The tools are defined in their own files, so Runtime holds them through a
// deleter those files define.
struct ToolDelete {
  void operator()(StatsCore *Core) const noexcept;
  void operator()(ProfilerCore *Core) const noexcept;
  void operator()(DebugCore *Core) const noexcept;
};

// Wakes posted from other threads, applied on the state's own thread. Shared,
// so a promise settled after its state is gone posts somewhere harmless.
struct Mailbox {
  std::mutex Lock;
  std::condition_variable Posted;
  std::vector<std::pair<const void *, std::function<int(void *)>>> Entries;
  std::atomic<bool> Full{false};
  bool Open = true;
};

// What a TaskHandle reads: written on the state's thread as the task ends.
struct TaskRecord {
  Runtime *Owner = nullptr;
  std::shared_ptr<Liveness> Life;
  std::uint64_t Id = 0;
  std::atomic<TaskStatus> Status{TaskStatus::Running};
  ErrorDiagnostic Error;
  ValuePack Results;
  std::vector<std::function<void(const TaskHandle &)>> Callbacks;

  static void Settle(const std::shared_ptr<TaskRecord> &Record,
                     TaskStatus Status, ErrorDiagnostic Error,
                     ValuePack Results);
};

struct Task {
  lua_State *Co = nullptr;
  int ThreadRef = LUA_NOREF;
  std::uint64_t Id = 0;
  double Due = 0.0;
  bool Dead = false;

  // True while the coroutine is inside lua_resume, so a nested pump skips it.
  bool Running = false;

  // Non-null while parked on an external event; only Wake clears it.
  const void *WaitKey = nullptr;

  // Pushes the values a Wake wants the task to resume with.
  std::function<int(void *)> Resume;

  // Arguments already on the coroutine's stack for its first resume.
  int StartArgs = 0;

  // A coroutine a script made that began waiting, so the scheduler took it
  // over.
  bool Adopted = false;

  // The call that parked the task returns the seconds that passed.
  bool Elapsed = false;
  double Since = 0.0;

  // Set when the host holds a TaskHandle for this task: its result is kept.
  std::shared_ptr<TaskRecord> Record;
};

struct MemoryArena {
  std::size_t Used = 0;
  std::size_t Limit = 0;
};

inline void *LunaAllocate(void *Ud, void *Pointer, std::size_t OldSize,
                          std::size_t NewSize) {
  auto *Arena = static_cast<MemoryArena *>(Ud);
  if (NewSize == 0) {
    std::free(Pointer);
    Arena->Used -= OldSize;
    return nullptr;
  }

  const std::size_t Base = Arena->Used - OldSize;
  if (Arena->Limit != 0 &&
      (NewSize > Arena->Limit || Base > Arena->Limit - NewSize))
    return nullptr;

  void *Fresh = std::realloc(Pointer, NewSize);
  if (!Fresh)
    return nullptr;

  Arena->Used = Base + NewSize;
  return Fresh;
}

struct Runtime {
  State *Owner = nullptr;
  StateOptions Settings;
  lua_State *L = nullptr;
  Model World;
  MemoryArena Memory;
  // Shared with delegates and chunks, which may outlive this object.
  std::shared_ptr<Liveness> Token = std::make_shared<Liveness>();
  std::atomic<bool> Stop{false};
  // Written by whichever thread asks for the stop, read by the VM thread.
  std::mutex StopLock;
  std::string StopReason;
  std::uint64_t Steps = 0;
  bool BudgetTripped = false;
  bool LastInterrupted = false;
  double Clock = 0.0;
  // A closure made at start-up that runs a job under lua_pcall, so setting a
  // guarded call up allocates nothing and cannot itself run out of memory.
  int GuardRef = LUA_NOREF;
  // In ascending Id order: a task is appended with the next id, and
  // compaction keeps the order, so Cancel finds a handle by binary search.
  std::vector<Task> Tasks;
  // How many live tasks are parked on each wait key, so HasWaiters is a lookup
  // and Wake can stop once it has found them all.
  std::unordered_map<const void *, std::size_t> WaitCounts;
  // No live task is due before this. A tick that comes earlier has nothing to
  // run and skips the walk over the task list. Every write to a task's Due
  // lowers it (NoteDue), and a full walk recomputes it.
  double NextDue = 0.0;
  // Wakes posted by other threads, applied on the state's own thread.
  std::shared_ptr<Mailbox> Mail = std::make_shared<Mailbox>();
  // Finished entries not yet reclaimed, and how many scheduler loops are
  // active.
  std::size_t DeadTasks = 0;
  int PumpDepth = 0;
  std::uint64_t NextId = 1;
  // The thread Delegate::Invoke runs on when no other invoke is using it.
  lua_State *SpareThread = nullptr;
  bool SpareBusy = false;
  bool HasRunning = false;
  std::size_t RunningIndex = 0;
  // What require reads modules through, and whether require is installed.
  ModuleLoader Modules;
  bool RequireInstalled = false;
  int ModuleCacheRef = LUA_NOREF;
  int ReloadRef = LUA_NOREF;
  std::uint64_t FailedTasks = 0;
  // Every bound callable pushed into this VM, on a circular list with this as
  // its head, so call statistics can reach callables that already exist.
  CallableHeader Callables;
  // The opt-in tools. Null until asked for, so a state that never uses them
  // pays a null check where they hook in, and nothing on a call.
  std::unique_ptr<StatsCore, ToolDelete> Stats;
  std::unique_ptr<ProfilerCore, ToolDelete> Profiler;
  std::unique_ptr<DebugCore, ToolDelete> Debug;
  explicit Runtime(State *InOwner) : Owner(InOwner), World(nullptr) {
    Callables.Prev = Callables.Next = &Callables;
  }

  ~Runtime();

  void RequestStop(std::string Reason) {
    {
      std::lock_guard<std::mutex> Guard(StopLock);
      StopReason = std::move(Reason);
    }
    Stop.store(true, std::memory_order_release);
  }

  void ClearStop() {
    Stop.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> Guard(StopLock);
    StopReason.clear();
  }

  std::string StopText() {
    std::lock_guard<std::mutex> Guard(StopLock);
    return StopReason;
  }

  Runtime(const Runtime &) = delete;
  Runtime &operator=(const Runtime &) = delete;
};

// Runs Work under lua_pcall on the main thread. A Lua error (out of memory, a
// read-only table) or a marshalling error comes back as text in Failure instead
// of unwinding into the host.
// The job RunGuarded runs: a function and what it works on, so a lambda is
// passed by address instead of being copied into a std::function.
struct GuardJob {
  void (*Run)(void *) = nullptr;
  void *Context = nullptr;
};

bool RunGuardedJob(Runtime &R, const GuardJob &Job, std::string &Failure);

template <class F> bool RunGuarded(Runtime &R, F &&Work, std::string &Failure) {
  using Body = std::remove_reference_t<F>;
  const GuardJob Job{[](void *Context) { (*static_cast<Body *>(Context))(); },
                     const_cast<void *>(static_cast<const void *>(&Work))};
  return RunGuardedJob(R, Job, Failure);
}

inline Runtime *RuntimeFromLua(lua_State *L) noexcept {
  lua_Callbacks *Callbacks = lua_callbacks(L);
  return Callbacks ? static_cast<Runtime *>(Callbacks->userdata) : nullptr;
}

void DebugInterrupt(Runtime &R, lua_State *L);
bool DebugPauseWanted(const Runtime &R) noexcept;
void DebugForget(Runtime &R, lua_State *Thread) noexcept;
void DebugNoteChunk(Runtime &R, lua_State *L, const char *Name);
void DebugRelease(Runtime &R) noexcept;
int ResumeAfterBreak(Runtime &R, lua_State *Co);
void ProfilerSample(Runtime &R, lua_State *L);
bool ProfilerDue(const Runtime &R) noexcept;
void StopTools(Runtime &R) noexcept;
void ArmInterrupt(lua_State *L);
void DisarmInterruptIfIdle(Runtime &R);
void PostToMailbox(Mailbox &Mail, const void *Key,
                   std::function<int(void *)> Values);
void FinishRecord(Runtime &R, std::size_t Index, const ErrorDiagnostic *Failure);
void DropRecord(Runtime &R, std::size_t Index);

inline Model *ModelFromLua(lua_State *L) noexcept {
  Runtime *R = RuntimeFromLua(L);
  return R ? &R->World : nullptr;
}

int ClassIndex(lua_State *L);
int ClassNamecall(lua_State *L);
void DestroyTaggedObject(lua_State *L, void *Memory);
int OverloadDispatch(lua_State *L);
int OverloadThunk(lua_State *L, void *Set);
int ClassNewIndex(lua_State *L);
int ClassIsA(lua_State *L);
int ClassIter(lua_State *L);
int ClassIterStep(lua_State *L);
} // namespace detail
} // namespace luna
