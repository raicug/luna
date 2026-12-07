# Statistics and profiling

Three tools for seeing what a state is doing: a snapshot of its memory, collector and tasks; per-binding call counts and time; and a sampling profiler of script functions. The second and third are off until asked for, and cost nothing on the call path while off.

`#include <luna/stats.hpp>` (or `<luna/luna.hpp>`).

## Runtime statistics

```cpp
const luna::RuntimeStatistics stats = state.Statistics();
std::printf("%zu bytes, %u tasks (%u parked)\n", stats.MemoryUsed, stats.Tasks,
            stats.TasksParked);
```

| Field | Meaning |
| --- | --- |
| `MemoryUsed`, `MemoryLimit` | Bytes the VM holds, and the ceiling (0 for none) |
| `GcHeapBytes`, `GcRunning` | The heap as the collector counts it, and whether it runs |
| `Tasks` | Tasks alive |
| `TasksReady`, `TasksSleeping`, `TasksParked` | Of those: due now, waiting for a time, waiting for a wake (a signal, a promise) |
| `TasksStarted`, `TasksFailed` | Tasks ever made, and those that failed with an error |
| `TaskSlots` | Scheduler entries, finished ones not yet reclaimed included |
| `Clock` | The scheduler's virtual clock |
| `Symbols`, `Callables` | Registered symbols, and bound callables alive in the VM |
| `CallStatistics`, `Profiling`, `Debugging` | Which opt-in tools are on |

Taking one reads counters the state keeps anyway and walks the task list once. `state.CollectGarbage()` runs a full collection and returns the bytes it freed.

## Call statistics

```cpp
state.EnableCallStatistics();            // counts and times every bound callable
// ... run scripts ...
for (const luna::CallStatistic &call : state.CallStatistics())
  std::printf("%-30s %8llu calls %6llu errors %10lld ns\n", call.Name.c_str(),
              (unsigned long long)call.Calls, (unsigned long long)call.Errors,
              (long long)call.Time.count());
state.DisableCallStatistics();
```

| Call | Meaning |
| --- | --- |
| `EnableCallStatistics({Timed})` | Counts calls into every bound callable, those registered later included. `Timed = false` counts without reading the clock. |
| `DisableCallStatistics()` | Stops counting. The counts so far stay readable. |
| `CallStatistics()` | The counts, busiest first: by time when timed, else by calls |
| `ResetCallStatistics()` | Sets every count back to zero |

An entry is named as its callable was registered: `Add`, `Tools.Text.Trim`, `Studio.Sprite.Resize`, `Studio.Sprite.Width` for a property (its getter and setter share the entry). Every callable registered under one name adds to one entry, so an overload set and the copies a class keeps of a member are counted together. `Errors` counts calls that raised, a bad argument or an exception. A call that yields is timed up to the yield.

### What it costs

Off, nothing: a bound callable is reached through its thunk, and counting swaps that thunk for one that counts and then runs the original. Switching off puts the original back, and a method call's cached thunk is rebuilt. The benchmark gate "method call, call statistics used then off" holds the difference from a state that never counted to noise.

On, a timed call costs two reads of the steady clock, about 60 ns with MSVC on Windows; an untimed one an increment.

## The profiler

```cpp
luna::ProfilerOptions options;
options.Interval = std::chrono::microseconds(500);
state.StartProfiler(options);
// ... run scripts ...
const luna::ProfileReport report = state.StopProfiler();

for (const luna::ProfileEntry &entry : report.Functions())
  std::printf("%-24s %s:%d  self %llu  total %llu\n", entry.Function.c_str(),
              entry.Chunk.c_str(), entry.Line, (unsigned long long)entry.Self,
              (unsigned long long)entry.Total);

std::ofstream("profile.folded") << report.Folded();   // for a flame graph
```

The profiler samples: every `Interval`, a thread of its own marks a sample due, and the running script takes it at its next safepoint (a loop back edge, a call or a return) by walking its stack.

| `ProfileReport` | Meaning |
| --- | --- |
| `Samples()`, `Duration()` | Samples taken, and how long the profiler ran |
| `Functions()` | Every function seen, most `Self` samples first |
| `Stacks()` | Each distinct stack, outermost frame first, with its count |
| `Folded()` | The stacks as `frame;frame;frame count` lines, the input flame graph tools read |

A `ProfileEntry` names the function (`busy`, `<anonymous>`, or `[C] name` for a native one, a bound callable included), its chunk and the line it starts on. `Self` counts samples taken in the function itself, `Total` those with it anywhere on the stack. A frame is written `name (chunk:line)`, or `[C] name`.

Things to know:

- Time inside a native call is not sampled while the call runs, because there is no safepoint in it. The sample lands at the next safepoint after the call returns, in its caller.
- Only running scripts are sampled. A state idle between ticks takes no samples, so `Samples()` measures script time, not wall time.
- The interval is a floor: the operating system decides how soon a sleeping thread wakes. On Windows the profiler asks for a 1 ms timer period while it runs.
- `StartProfiler` returns false if the profiler is already running.

### What it costs

Off, nothing. The profiler uses the interrupt hook, which luna installs only when something needs it, and `StopProfiler` takes it away again unless an instruction budget, a pending `RequestInterrupt` or a debugger's pause request still needs it. The benchmark gate "Luau call loop, profiler used then stopped" holds the difference from a plain state to noise.

While it runs, every safepoint calls the hook, which checks whether a sample is due: about 13 ns per iteration of a loop that makes one call, against 18 ns for the loop itself.

---

[← Previous: Reflection and definitions](reflection-and-definitions.md) · [Documentation index](README.md) · [Next: Debugging →](debugging.md)
