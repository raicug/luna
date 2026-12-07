# Statistics and profiling

Three tools show what a state is doing: a snapshot of its memory, garbage collector and tasks; call counts and time for each registered function; and a sampling profiler of script functions. The second and third are off until asked for and cost nothing while off. This page covers all three.

```cpp
state.EnableCallStatistics();
state.StartProfiler();

RunFrame(state);

const luna::ProfileReport report = state.StopProfiler();
for (const luna::CallStatistic &call : state.CallStatistics())
  std::printf("%-30s %8llu calls %10lld ns\n", call.Name.c_str(),
              (unsigned long long)call.Calls, (long long)call.Time.count());
std::ofstream("profile.folded") << report.Folded();
```

`#include <luna/stats.hpp>`, or `<luna/luna.hpp>`.

## Runtime statistics

```cpp
const luna::RuntimeStatistics stats = state.Statistics();
std::printf("%zu bytes, %u tasks (%u parked)\n", stats.MemoryUsed, stats.Tasks,
            stats.TasksParked);
```

| Field | Meaning |
| --- | --- |
| `MemoryUsed`, `MemoryLimit` | Bytes the VM holds, and the ceiling (0 for none) |
| `GcHeapBytes`, `GcRunning` | The heap as the garbage collector counts it, and whether the collector runs |
| `Tasks` | Tasks alive |
| `TasksReady`, `TasksSleeping`, `TasksParked` | Of those: due now, waiting for a time, waiting for a wake (a signal, a promise) |
| `TasksStarted`, `TasksFailed` | Tasks ever made, and those that failed with an error |
| `TaskSlots` | Scheduler entries, finished ones not yet reclaimed included |
| `Clock` | The scheduler's virtual clock, in seconds |
| `Symbols` | Registered symbols |
| `Callables` | Bound functions alive in the VM. One name can have several: a method is kept both as a function and as a bare callable. |
| `CallStatistics`, `Profiling`, `Debugging` | Which of the opt-in tools are on |

Taking a snapshot reads counters the state keeps anyway and walks the task list once. `state.CollectGarbage()` runs a full collection and returns the bytes it freed.

## Call statistics

| Call | What it does |
| --- | --- |
| `EnableCallStatistics([options])` | Counts calls into every registered function, including ones registered later |
| `DisableCallStatistics()` | Stops counting. The counts so far stay readable. |
| `CallStatistics()` | The counts, busiest first: by time when timed, otherwise by calls. Names with no calls are left out. |
| `ResetCallStatistics()` | Sets every count back to zero |

| Option | Default | Meaning |
| --- | --- | --- |
| `Timed` | `true` | Measure time as well as count. Off, a counted call costs one increment. |

| `CallStatistic` field | Meaning |
| --- | --- |
| `Name` | The name the function was registered under |
| `Calls` | How many times it was called |
| `Errors` | Calls that raised an error: a bad argument or an exception |
| `Time` | Time spent inside it, when timed. A call that yields is timed up to the yield. |

An entry is named as its function was registered: `Add`, `Tools.Text.Trim`, `Studio.Sprite.Resize`, or `Studio.Sprite.Width` for a property, whose getter and setter share the entry. Every function registered under one name adds to one entry, so the candidates of an overload set are counted together.

Each registered function is reached through a pointer to the code that runs it. Counting swaps that pointer for one to a counting wrapper, and switching off puts the original back. A method call's cached pointer is rebuilt at the next call.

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
```

| Call | What it does |
| --- | --- |
| `StartProfiler([options])` | Starts sampling. False if the profiler is already running. |
| `StopProfiler()` | Stops and returns a `ProfileReport` |
| `IsProfiling()` | Whether it is running |

| Option | Default | Meaning |
| --- | --- | --- |
| `Interval` | 1000 µs | How often a sample is taken |

The profiler samples. Every `Interval`, a thread of its own marks a sample as due, and the running script takes it at its next safepoint (a loop back edge, a call or a return) by walking its stack.

| `ProfileReport` call | What it does |
| --- | --- |
| `Samples()` | Samples taken |
| `Duration()` | How long the profiler ran |
| `Functions()` | Every function seen, as `ProfileEntry`s, most `Self` samples first |
| `Stacks()` | Each distinct stack, outermost frame first, with its count |
| `Folded()` | The stacks as `frame;frame;frame count` lines, the input flame graph tools read |

| `ProfileEntry` field | Meaning |
| --- | --- |
| `Function` | `busy`, `<anonymous>`, or `[C] name` for a native function, a registered one included |
| `Chunk`, `Line` | The chunk it was compiled from and the line it starts on. `[C]` for a native function. |
| `Self` | Samples taken in the function itself |
| `Total` | Samples with the function anywhere on the stack |

In stacks, a frame is written `name (chunk:line)`, or `[C] name`.

Some things to know when reading a report:

- Time inside a native call is not sampled while it runs, because there is no safepoint in it. The sample lands at the next safepoint after it returns, in its caller.
- Only running scripts are sampled. A state idle between ticks takes no samples, so `Samples()` measures script time, not wall time.
- The interval is a minimum: the operating system decides how soon a sleeping thread wakes. On Windows the profiler asks for a 1 ms timer period while it runs.

## What it costs

Off, nothing. Call statistics put back the functions' original code pointers. The profiler uses the interrupt hook, which luna installs only when something needs it; `StopProfiler` removes it again unless an instruction budget, a task budget, a pending `RequestInterrupt` or a debugger's pause request still needs it.

On, a timed call costs two reads of the steady clock, about 60 ns with MSVC on Windows, and an untimed one an increment. While the profiler runs, every safepoint calls the hook to check whether a sample is due: about 13 ns per iteration of a loop that makes one call, against 18 ns for the loop itself.

---

[← Previous: Reflection and definitions](reflection-and-definitions.md) · [Documentation index](README.md) · [Next: Debugging →](debugging.md)
