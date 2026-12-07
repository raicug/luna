#include "runtime.hpp"

#include <luna/debug.hpp>
#include <luna/state.hpp>
#include <luna/stats.hpp>

#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
// The sampler sleeps between samples; Windows wakes a sleeping thread on a
// 15.6 ms tick unless asked for a finer one while the profiler runs.
extern "C" __declspec(dllimport) unsigned int __stdcall timeBeginPeriod(
    unsigned int Period);
extern "C" __declspec(dllimport) unsigned int __stdcall timeEndPeriod(
    unsigned int Period);
#pragma comment(lib, "winmm.lib")
#endif

namespace luna {
namespace detail {
struct CallCounters {
  std::uint64_t Calls = 0;
  std::uint64_t Errors = 0;
  std::uint64_t Nanoseconds = 0;
  bool Timed = true;
};

struct StatsCore {
  bool Enabled = false;
  bool Timed = true;
  // Stable addresses: a callable's header points into this map.
  std::unordered_map<std::string, std::unique_ptr<CallCounters>> ByName;

  CallCounters &CountersFor(const std::string &Name) {
    std::unique_ptr<CallCounters> &Slot = ByName[Name];
    if (!Slot)
      Slot = std::make_unique<CallCounters>();
    Slot->Timed = Timed;
    return *Slot;
  }
};

struct ProfilerCore {
  std::atomic<bool> Due{false};
  std::chrono::steady_clock::time_point Started;
  std::chrono::microseconds Interval{1000};
  std::uint64_t Samples = 0;
  std::unordered_map<std::string, std::uint64_t> Stacks;

  std::mutex Lock;
  std::condition_variable Wake;
  bool Quit = false;
  bool FinePeriod = false;
  std::thread Sampler;

  void Start() {
#if defined(_WIN32)
    timeBeginPeriod(1);
    FinePeriod = true;
#endif
    Sampler = std::thread([this] {
      std::unique_lock<std::mutex> Guard(Lock);
      while (!Quit) {
        if (Wake.wait_for(Guard, Interval, [this] { return Quit; }))
          break;
        Due.store(true, std::memory_order_relaxed);
      }
    });
  }

  void Stop() noexcept {
    {
      std::lock_guard<std::mutex> Guard(Lock);
      Quit = true;
    }
    Wake.notify_all();
    if (Sampler.joinable())
      Sampler.join();
#if defined(_WIN32)
    if (FinePeriod)
      timeEndPeriod(1);
    FinePeriod = false;
#endif
  }

  ~ProfilerCore() { Stop(); }
};

namespace {
// Runs the callable's own thunk and adds to its name's counters. Errors leave
// by an exception (Luau raises errors as C++ exceptions here), so the guard's
// destructor still records the call.
int CountingThunk(lua_State *L, void *Context) {
  auto *Header = static_cast<CallableHeader *>(Context);
  CallCounters &Counters = *Header->Counters;
  ++Counters.Calls;
  if (!Counters.Timed) {
    struct Guard {
      CallCounters &Counters;
      int Unwinding = std::uncaught_exceptions();
      ~Guard() {
        if (std::uncaught_exceptions() > Unwinding)
          ++Counters.Errors;
      }
    } Watch{Counters};
    return Header->Original(L, Context);
  }
  struct Timer {
    CallCounters &Counters;
    std::chrono::steady_clock::time_point Start =
        std::chrono::steady_clock::now();
    int Unwinding = std::uncaught_exceptions();
    ~Timer() {
      Counters.Nanoseconds += static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now() - Start)
              .count());
      if (std::uncaught_exceptions() > Unwinding)
        ++Counters.Errors;
    }
  } Watch{Counters};
  return Header->Original(L, Context);
}

void Count(StatsCore &Stats, CallableHeader &Header) {
  if (Header.Original || !Header.Thunk)
    return;
  Header.Counters = &Stats.CountersFor(Header.Name);
  Header.Original = Header.Thunk;
  Header.Thunk = &CountingThunk;
}

void Uncount(CallableHeader &Header) {
  if (!Header.Original)
    return;
  Header.Thunk = Header.Original;
  Header.Original = nullptr;
  Header.Counters = nullptr;
}

std::string FrameName(const lua_Debug &Frame) {
  std::string Text;
  if (Frame.what && Frame.what[0] == 'C')
    Text = "[C] ";
  Text += Frame.name && *Frame.name ? Frame.name : "<anonymous>";
  return Text;
}

std::string FrameKey(const lua_Debug &Frame) {
  std::string Key = FrameName(Frame);
  if (!(Frame.what && Frame.what[0] == 'C')) {
    Key += " (";
    Key += Frame.short_src;
    Key += ':';
    Key += std::to_string(Frame.linedefined);
    Key += ')';
  }
  return Key;
}
} // namespace

void ToolDelete::operator()(StatsCore *Core) const noexcept { delete Core; }
void ToolDelete::operator()(ProfilerCore *Core) const noexcept { delete Core; }

void ListCallable(lua_State *L, CallableHeader *Header) noexcept {
  Runtime *R = RuntimeFromLua(L);
  if (!R || Header->Prev)
    return;
  CallableHeader &Head = R->Callables;
  Header->Next = Head.Next;
  Header->Prev = &Head;
  Head.Next->Prev = Header;
  Head.Next = Header;
  if (R->Stats && R->Stats->Enabled)
    Count(*R->Stats, *Header);
}

bool ProfilerDue(const Runtime &R) noexcept {
  return R.Profiler->Due.load(std::memory_order_relaxed);
}

void ProfilerSample(Runtime &R, lua_State *L) {
  ProfilerCore &Profiler = *R.Profiler;
  Profiler.Due.store(false, std::memory_order_relaxed);
  std::vector<std::string> Frames;
  lua_Debug Frame;
  for (int Level = 0; lua_getinfo(L, Level, "sn", &Frame) != 0; ++Level)
    Frames.push_back(FrameKey(Frame));
  if (Frames.empty())
    return;
  std::string Key;
  for (std::size_t Index = Frames.size(); Index-- > 0;) {
    Key += Frames[Index];
    if (Index != 0)
      Key += ';';
  }
  ++Profiler.Stacks[Key];
  ++Profiler.Samples;
}

void StopTools(Runtime &R) noexcept {
  if (R.Profiler)
    R.Profiler->Stop();
  R.Profiler.reset();
  if (R.Debug)
    DebugRelease(R);
  // The callables are about to be freed with the VM; nothing to restore.
  R.Stats.reset();
}
} // namespace detail

std::string ProfileReport::Folded() const {
  std::string Text;
  for (const auto &Stack : Stacks_) {
    Text += Stack.first;
    Text += ' ';
    Text += std::to_string(Stack.second);
    Text += '\n';
  }
  return Text;
}

RuntimeStatistics State::Statistics() const {
  RuntimeStatistics Stats;
  if (!Core)
    return Stats;
  const detail::Runtime &R = *Core;
  Stats.MemoryUsed = R.Memory.Used;
  Stats.MemoryLimit = R.Memory.Limit;
  if (R.L) {
    Stats.GcHeapBytes =
        static_cast<std::size_t>(lua_gc(R.L, LUA_GCCOUNT, 0)) * 1024u +
        static_cast<std::size_t>(lua_gc(R.L, LUA_GCCOUNTB, 0));
    Stats.GcRunning = lua_gc(R.L, LUA_GCISRUNNING, 0) != 0;
  }
  for (const detail::Task &Entry : R.Tasks) {
    if (Entry.Dead)
      continue;
    ++Stats.Tasks;
    if (Entry.WaitKey)
      ++Stats.TasksParked;
    else if (Entry.Due > R.Clock)
      ++Stats.TasksSleeping;
    else
      ++Stats.TasksReady;
  }
  Stats.TasksStarted = R.NextId - 1;
  Stats.TasksFailed = R.FailedTasks;
  Stats.TaskSlots = R.Tasks.size();
  Stats.Clock = R.Clock;
  Stats.Symbols = R.World.SymbolCount();
  for (const detail::CallableHeader *Cursor = R.Callables.Next;
       Cursor != &R.Callables; Cursor = Cursor->Next)
    ++Stats.Callables;
  Stats.CallStatistics = R.Stats && R.Stats->Enabled;
  Stats.Profiling = R.Profiler != nullptr;
  Stats.Debugging = R.Debug != nullptr;
  return Stats;
}

std::size_t State::CollectGarbage() {
  if (!IsReady())
    return 0;
  const std::size_t Before = Core->Memory.Used;
  lua_gc(Core->L, LUA_GCCOLLECT, 0);
  const std::size_t After = Core->Memory.Used;
  return Before > After ? Before - After : 0;
}

void State::EnableCallStatistics(CallStatisticsOptions Options) {
  if (!IsReady())
    return;
  detail::Runtime &R = *Core;
  if (!R.Stats)
    R.Stats.reset(new detail::StatsCore());
  detail::StatsCore &Stats = *R.Stats;
  if (Stats.Enabled && Stats.Timed == Options.Timed)
    return;
  for (detail::CallableHeader *Cursor = R.Callables.Next;
       Cursor != &R.Callables; Cursor = Cursor->Next)
    detail::Uncount(*Cursor);
  Stats.Enabled = true;
  Stats.Timed = Options.Timed;
  for (detail::CallableHeader *Cursor = R.Callables.Next;
       Cursor != &R.Callables; Cursor = Cursor->Next)
    detail::Count(Stats, *Cursor);
  // __namecall keeps the thunks it found; it rebuilds when the model moves on.
  R.World.Touch();
}

void State::DisableCallStatistics() {
  if (!IsReady() || !Core->Stats || !Core->Stats->Enabled)
    return;
  detail::Runtime &R = *Core;
  for (detail::CallableHeader *Cursor = R.Callables.Next;
       Cursor != &R.Callables; Cursor = Cursor->Next)
    detail::Uncount(*Cursor);
  R.Stats->Enabled = false;
  R.World.Touch();
}

std::vector<CallStatistic> State::CallStatistics() const {
  std::vector<CallStatistic> List;
  if (!Core || !Core->Stats)
    return List;
  for (const auto &Entry : Core->Stats->ByName) {
    if (Entry.second->Calls == 0)
      continue;
    CallStatistic One;
    One.Name = Entry.first;
    One.Calls = Entry.second->Calls;
    One.Errors = Entry.second->Errors;
    One.Time = std::chrono::nanoseconds(
        static_cast<std::chrono::nanoseconds::rep>(Entry.second->Nanoseconds));
    List.push_back(std::move(One));
  }
  std::sort(List.begin(), List.end(),
            [](const CallStatistic &A, const CallStatistic &B) {
              if (A.Time != B.Time)
                return A.Time > B.Time;
              if (A.Calls != B.Calls)
                return A.Calls > B.Calls;
              return A.Name < B.Name;
            });
  return List;
}

void State::ResetCallStatistics() {
  if (!Core || !Core->Stats)
    return;
  for (auto &Entry : Core->Stats->ByName) {
    Entry.second->Calls = 0;
    Entry.second->Errors = 0;
    Entry.second->Nanoseconds = 0;
  }
}

bool State::StartProfiler(ProfilerOptions Options) {
  if (!IsReady() || Core->Profiler)
    return false;
  detail::Runtime &R = *Core;
  std::unique_ptr<detail::ProfilerCore, detail::ToolDelete> Profiler(
      new detail::ProfilerCore());
  Profiler->Interval = Options.Interval.count() > 0
                           ? Options.Interval
                           : std::chrono::microseconds(1);
  Profiler->Started = std::chrono::steady_clock::now();
  R.Profiler = std::move(Profiler);
  R.Profiler->Start();
  detail::ArmInterrupt(R.L);
  return true;
}

ProfileReport State::StopProfiler() {
  ProfileReport Report;
  if (!Core || !Core->Profiler)
    return Report;
  detail::Runtime &R = *Core;
  std::unique_ptr<detail::ProfilerCore, detail::ToolDelete> Profiler =
      std::move(R.Profiler);
  Profiler->Stop();
  detail::DisarmInterruptIfIdle(R);

  Report.Samples_ = Profiler->Samples;
  Report.Duration_ = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now() - Profiler->Started);
  for (const auto &Stack : Profiler->Stacks)
    Report.Stacks_.emplace_back(Stack.first, Stack.second);
  std::sort(Report.Stacks_.begin(), Report.Stacks_.end(),
            [](const auto &A, const auto &B) {
              return A.second != B.second ? A.second > B.second
                                          : A.first < B.first;
            });

  // Self goes to the innermost frame; Total once to every distinct frame.
  std::unordered_map<std::string, ProfileEntry> Functions;
  for (const auto &Stack : Report.Stacks_) {
    std::vector<std::string> Frames;
    std::size_t Start = 0;
    for (;;) {
      const std::size_t Split = Stack.first.find(';', Start);
      Frames.push_back(Stack.first.substr(Start, Split == std::string::npos
                                                     ? std::string::npos
                                                     : Split - Start));
      if (Split == std::string::npos)
        break;
      Start = Split + 1;
    }
    std::vector<std::string> Seen;
    for (std::size_t Index = 0; Index < Frames.size(); ++Index) {
      const std::string &Frame = Frames[Index];
      ProfileEntry &Entry = Functions[Frame];
      if (Entry.Function.empty()) {
        const std::size_t Open = Frame.rfind(" (");
        if (Open != std::string::npos && Frame.back() == ')') {
          Entry.Function = Frame.substr(0, Open);
          const std::string Where =
              Frame.substr(Open + 2, Frame.size() - Open - 3);
          const std::size_t Colon = Where.rfind(':');
          Entry.Chunk = Where.substr(0, Colon);
          Entry.Line = Colon == std::string::npos
                           ? 0
                           : std::atoi(Where.c_str() + Colon + 1);
        } else {
          Entry.Function = Frame;
          Entry.Chunk = "[C]";
        }
      }
      if (std::find(Seen.begin(), Seen.end(), Frame) == Seen.end()) {
        Entry.Total += Stack.second;
        Seen.push_back(Frame);
      }
      if (Index + 1 == Frames.size())
        Entry.Self += Stack.second;
    }
  }
  for (auto &Entry : Functions)
    Report.Functions_.push_back(std::move(Entry.second));
  std::sort(Report.Functions_.begin(), Report.Functions_.end(),
            [](const ProfileEntry &A, const ProfileEntry &B) {
              if (A.Self != B.Self)
                return A.Self > B.Self;
              if (A.Total != B.Total)
                return A.Total > B.Total;
              return A.Function < B.Function;
            });
  return Report;
}

bool State::IsProfiling() const noexcept {
  return Core && Core->Profiler != nullptr;
}
} // namespace luna
