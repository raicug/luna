# Async tasks and promises

A script can wait for native work the way it waits for time: its task yields, no thread is blocked, and the scheduler resumes it when the work is done. From the other side, the host can wait for a script: a `TaskHandle` says whether a task finished, how, and what it returned. This page covers promises, running work on a thread, task handles, and awaiting a task from the host.

```cpp
registry.Register("fetch", [&pool](std::string url) {
  luna::Promise<std::string> result;
  pool.Run([result, url] { result.Resolve(Download(url)); });   // any thread
  return result;
});
```

```lua
local body = fetch("https://example.com")   -- the task yields here
print(#body)
```

`#include <luna/async.hpp>` (or `<luna/luna.hpp>`) for `Promise`, `Async` and `FromFuture`. `TaskHandle` is in `<luna/state.hpp>`.

## Promises

A function that returns a `luna::Promise<T>` makes the script that called it wait until the promise is settled.

| Call | What it does |
| --- | --- |
| `Resolve(value)` | The waiting call returns `value`. Safe from any thread. |
| `Reject(message)` | The waiting call raises `message`. Safe from any thread. |
| `IsSettled()` | Whether either has happened |

The first of `Resolve` and `Reject` wins; later calls do nothing. Copies share one promise, so the host keeps one copy to settle later and returns another. `Promise<>` (`Promise<void>`) resolves with no value.

### What the script sees

| State of the promise when returned | The script |
| --- | --- |
| Pending | Parks. A settle posts a wake to the state, applied on the state's thread at its next `Tick`, or when `Execute` or `Await` runs the scheduler. The call then returns the value. |
| Already resolved | Gets the value at once |
| Already rejected | Gets an error, like an exception from the function: `luna:1: fetch: message` |
| Rejected while waiting | Gets an error at the line that waited: `luna:4: message`. `pcall` catches it. |
| Abandoned (every copy gone while pending) | Gets the error `the promise was abandoned`, so a script is never left waiting on a promise nobody can settle |

The value follows the return rules of any bound function: `std::tuple<double, std::string>` gives two values, a registered class is copied into the script. The value is copied once for each script waiting on it, so several tasks can wait on one promise.

### Where a promise can be waited on

Only a task can wait. Where nothing can yield (a handler the host runs with `Delegate::Invoke`, a metamethod), a function that returns a pending promise fails with `cannot wait here`, as `wait` does.

A promise is waited on in one state. A second state that tries gets the error `the promise is awaited in another state`.

`Execute` of a script that waits on a promise returns at once with `IsPending()` true. The task carries on from a later `Tick`.

## Running work on a thread

`luna::Async(work)` runs `work` on a new thread and returns a promise of its result. An exception from `work` rejects the promise with its message.

```cpp
registry.Register("hash", [](std::string data) {
  return luna::Async([data] { return Sha256(data); });
});
```

`luna::FromFuture(future)` does the same for a `std::future`, or anything with a blocking `get()`: a thread waits on it and settles the promise.

```cpp
registry.Register("load", [](std::string path) {
  return luna::FromFuture(std::async(std::launch::async, ReadFile, path));
});
```

Both start one detached thread per call by default. For a lot of calls, settle promises from your own thread pool, or pass an executor to `Async(work, post)`. The executor takes a `std::function<void()>` and decides where to run it; luna does not own a thread pool.

## Task handles

`State::Spawn` returns a number. These calls return a `TaskHandle`, which keeps the task's outcome:

| Call | Starts |
| --- | --- |
| `state.SpawnTask(source[, name[, budget]])` | Source, as `Spawn` does. Source that does not compile gives a handle that has already failed with the compile error. |
| `chunk.Start([arguments[, budget]])` | A loaded chunk, as `Chunk::Call` does |
| `state.Track(handle)` | Nothing. Attaches to a task already running, however it started (`Spawn`, `Delegate::Defer`, `task.spawn`). Invalid when no such task is alive. |

| `TaskHandle` call | What it does |
| --- | --- |
| `IsValid()` | Whether the handle refers to a task |
| `Id()` | The scheduler's handle, as `Spawn` returns and `Cancel` takes |
| `Status()` | `Running`, `Succeeded`, `Failed` or `Cancelled` |
| `IsDone()` | Whether the status is not `Running` |
| `Results()` | What the task's function returned, as a `ValuePack`, once it succeeded |
| `Error()` | The failure when it failed or was cancelled, otherwise null |
| `OnDone(callback)` | Calls `callback` on the state's thread when the task ends, or at once if it already has |
| `Cancel()` | Cancels the task. Its status becomes `Cancelled`. |

```cpp
luna::TaskHandle job = state.SpawnTask("task.wait(2) return 6 * 7", "job");
job.OnDone([](const luna::TaskHandle &done) {
  std::printf("%g\n", done.Results().At(0).AsNumber());
});
```

A task that ends without finishing reports `Cancelled`: one cancelled with `Cancel`, or a coroutine the script took back before the scheduler resumed it. A copy of a handle shares its record with the original.

### Awaiting a task from the host

```cpp
luna::TaskHandle download = state.SpawnTask("return fetch(url)");
const luna::ExecutionResult result = state.Await(download, std::chrono::seconds(10));
if (result.IsPending()) { /* still waiting on the network */ }
```

`Await(handle, timeout)` runs the scheduler until the task ends, the way `Execute` runs its own script: everything that comes due on the way runs, and a wait moves the clock forward. A task parked on a wake (a promise, a signal) can only be resumed by a wake, so `Await` waits up to `timeout` of real time for another thread to post one, then returns a pending result.

The default timeout is zero: `Await` runs what it can and returns. `Await` fails for an empty handle, a handle of another state, and a task awaiting itself.

### Threads

A handle is written on the state's thread as its task ends. Read it there, or from another thread once `IsDone()` is true; the status is published after the results.

## How it works

A promise parks its task with the same `Wait` a signal uses, keyed on the promise. Settling posts a wake through the state's mailbox, the queue `PostWake` uses, so it is safe from any thread and outlives the state: a promise settled after its state is gone posts nowhere. The resume pushes the value or, for a rejection, makes the waiting call raise it. The same is open to any `PostWake`: a values function that pushes one value and returns `-1` makes the parked call raise that value.

## What it costs

A function that returns no promise pays nothing. A promise that is waited on, resolved and resumed costs about 1 µs, most of it the wake going through the mailbox. `Async` and `FromFuture` add a thread each.

---

[← Previous: Tasks and scheduling](tasks-and-scheduling.md) · [Documentation index](README.md) · [Next: Signals and delegates →](signals-and-delegates.md)
