#pragma once

// Runtime statistics, per-binding call statistics and a sampling profiler.
// Everything here is opt-in: a state that never asks pays nothing for it.

#include <luna/fwd.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace luna {
// A picture of a state at one moment. Cheap to take: it reads counters the
// state keeps anyway and walks the task list once.
struct RuntimeStatistics {
  // Bytes the VM holds, and the ceiling (0 for none), as State::MemoryUsed and
  // StateOptions::MemoryLimitBytes.
  std::size_t MemoryUsed = 0;
  std::size_t MemoryLimit = 0;
  // The heap as the garbage collector counts it, in bytes, and whether the
  // collector is running.
  std::size_t GcHeapBytes = 0;
  bool GcRunning = true;

  // Tasks alive, split by what they wait for: due now, sleeping until a time,
  // or parked until a Wake (a signal, a promise).
  std::uint32_t Tasks = 0;
  std::uint32_t TasksReady = 0;
  std::uint32_t TasksSleeping = 0;
  std::uint32_t TasksParked = 0;
  std::uint64_t TasksStarted = 0;
  std::uint64_t TasksFailed = 0;
  // Scheduler entries, finished ones not yet reclaimed included.
  std::size_t TaskSlots = 0;
  double Clock = 0.0;

  // What is registered: symbols, and bound callables alive in the VM (a name
  // can have several: a method is pushed as a closure and a bare callable).
  std::size_t Symbols = 0;
  std::size_t Callables = 0;

  bool CallStatistics = false;
  bool Profiling = false;
  bool Debugging = false;
};

// One bound callable's counts, under the name it was registered with
// ("Studio.Sprite.Resize"). Overloads and the copies a class keeps of a
// member share one entry.
struct CallStatistic {
  std::string Name;
  std::uint64_t Calls = 0;
  // Calls that raised an error (a bad argument, an exception).
  std::uint64_t Errors = 0;
  // Time spent inside the callable, when timing was asked for. A call that
  // yields is timed up to the yield.
  std::chrono::nanoseconds Time{0};
};

struct CallStatisticsOptions {
  // Measure time as well as count. Off, a counted call costs an increment.
  bool Timed = true;
};

struct ProfilerOptions {
  // How often a sample is taken. A sample lands on the next safepoint (a loop
  // back edge, a call or a return) after the interval elapses.
  std::chrono::microseconds Interval{1000};
};

// One function's share of the samples. Self counts samples taken in the
// function itself, Total those with it anywhere on the stack.
struct ProfileEntry {
  // "name" for a named function, "<anonymous>" otherwise, "[C] name" for a
  // native one.
  std::string Function;
  // The chunk it was compiled from ("luna", a module name, "[C]") and the line
  // it starts on.
  std::string Chunk;
  int Line = 0;
  std::uint64_t Self = 0;
  std::uint64_t Total = 0;
};

class ProfileReport {
public:
  [[nodiscard]] std::uint64_t Samples() const noexcept { return Samples_; }
  [[nodiscard]] std::chrono::nanoseconds Duration() const noexcept {
    return Duration_;
  }
  // Every function seen, most Self samples first.
  [[nodiscard]] const std::vector<ProfileEntry> &Functions() const noexcept {
    return Functions_;
  }
  // Each distinct stack, outermost frame first, frames joined by ';', with its
  // sample count, most frequent first.
  [[nodiscard]] const std::vector<std::pair<std::string, std::uint64_t>> &
  Stacks() const noexcept {
    return Stacks_;
  }
  // The stacks in the "folded" form flame graph tools read: one
  // "frame;frame;frame count" per line.
  [[nodiscard]] std::string Folded() const;

private:
  friend struct detail::Runtime;
  friend class State;
  std::uint64_t Samples_ = 0;
  std::chrono::nanoseconds Duration_{0};
  std::vector<ProfileEntry> Functions_;
  std::vector<std::pair<std::string, std::uint64_t>> Stacks_;
};
} // namespace luna
