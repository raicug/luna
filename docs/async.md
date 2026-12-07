# Async tasks and promises

A script waits for native work the way it waits for time: its task yields, no thread is parked, and the scheduler resumes it when the work is done. The host sees scripts the same way from the other side: a `TaskHandle` says whether a task finished, how, and what it returned.

`#include <luna/async.hpp>` (or `<luna/luna.hpp>`) for `Promise`, `Async` and `FromFuture`. `TaskHandle` is in `<luna/state.hpp>`.

## Promises

A bound function that returns a `luna::Promise<T>` makes the script that called it wait for the promise to settle:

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

| Member | Meaning |
| --- | --- |
| `Resolve(value)` | The waiting call returns `value`. Safe from any thread. |
| `Reject(message)` | The waiting call raises `message`. Safe from any thread. |
| `IsSettled()` | Whether either has happened |

The first of `Resolve` and `Reject` wins; later ones do nothing. Copies share one promise, so the host keeps a copy to settle and returns another.

How a script sees it:

- **Pending.** The task parks on the promise. A settle posts a wake to the state, which applies it at its next `Tick`, or when `Execute` or `Await` pumps, on the state's own thread. The task then resumes with the value.
- **Already settled.** The call returns the value at once, or raises the rejection like any exception from the function (`luna:1: fetch: message`).
- **Rejected while waiting.** The call raises the message at the line that waited (`luna:4: message`). `pcall` catches it.
- **Abandoned.** When every copy of a pending promise is gone, it rejects with `the promise was abandoned`, so a script is never left parked on a promise nobody can settle.

What the value becomes follows the return rules of any bound function: `std::tuple<double, std::string>` gives two values, a registered class is copied into the script, `Promise<void>` (or `Promise<>`) returns nothing. `T` is copied for every script that waits on the promise, so several tasks can wait on one.

Only a task can wait. Called where nothing can yield (a handler the host runs with `Delegate::Invoke`, a metamethod), a function returning a pending promise fails with `cannot wait here`, as `wait` does. A promise is awaited in one state; a second state that waits on it gets an error.

`Execute` of a script that waits on a promise returns at once with `IsPending()` true; the task carries on from a later `Tick`.

## Running work on a thread

`luna::Async(work)` runs `work` on a thread of its own and returns a promise of its result. An exception `work` throws rejects the promise with its message.

```cpp
registry.Register("hash", [](std::string data) {
  return luna::Async([data] { return Sha256(data); });
});
```

`luna::FromFuture(future)` does the same for a `std::future` (or anything with a blocking `get()`): a thread waits on it and settles the promise.

```cpp
registry.Register("load", [](std::string path) {
  return luna::FromFuture(std::async(std::launch::async, ReadFile, path));
});
```

Both start one detached thread per call. For heavy traffic, settle promises from your own thread pool instead.

## Task handles

`State::Spawn` returns a number. These return a `TaskHandle`, which keeps the task's outcome:

| Call | Starts |
| --- | --- |
| `state.SpawnTask(source, name)` | Source text, as `Spawn` does. Source that does not compile gives a handle that has already failed with the compile error. |
| `chunk.Start(arguments)` | A loaded chunk, as `Chunk::Call` does |
| `state.Track(handle)` | Nothing: attaches to a task already running, however it started (`Spawn`, `Delegate::Defer`, `task.spawn`). Invalid when no such task is alive. |

| Member | Meaning |
| --- | --- |
| `IsValid()` | The handle refers to a task |
| `Id()` | The scheduler's handle, as `Spawn` returns and `Cancel` takes |
| `Status()` | `Running`, `Succeeded`, `Failed` or `Cancelled` |
| `IsDone()` | Not `Running` |
| `Results()` | What the task's function returned, as a `ValuePack`, once it succeeded |
| `Error()` | The failure when it failed or was cancelled; null otherwise |
| `OnDone(callback)` | Called on the state's thread when the task ends, or at once if it has |
| `Cancel()` | Cancels the task; its status becomes `Cancelled` |

```cpp
luna::TaskHandle job = state.SpawnTask("wait(2) return 6 * 7", "job");
job.OnDone([](const luna::TaskHandle &done) {
  std::printf("%g\n", done.Results().At(0).AsNumber());
});
```

A task that ends without finishing (cancelled, or a coroutine the script took back before the scheduler resumed it) reports `Cancelled`.

### Awaiting a task from the host

`state.Await(handle, timeout)` drives the scheduler until the task ends, the way `Execute` drives its own script: everything that comes due on the way runs, and a wait moves the clock forward. A task parked on a wake (a promise, a signal) can only be resumed by a wake, so `Await` waits up to `timeout` of real time for another thread to post one, then returns a pending result.

```cpp
luna::TaskHandle download = state.SpawnTask("return fetch(url)");
const luna::ExecutionResult result =
    state.Await(download, std::chrono::seconds(10));
if (result.IsPending()) { /* still waiting on the network */ }
```

The default timeout is zero: `Await` runs what it can and returns. `Await` fails for a handle of another state, and for a task awaiting itself.

### Threads

A handle is written on the state's thread, as its task ends. Read it there, or from another thread once `IsDone()` is true: the status is published after the results.

## Under the hood

A promise parks its task with the same `Wait` a signal uses, keyed on the promise. Settling posts a wake through the state's mailbox, the queue `PostWake` uses, so it is safe from any thread and outlives the state: a promise settled after its state is gone posts nowhere. The resume pushes the value, or, for a rejection, makes the parked call raise it with `lua_resumeerror`. That last path is open to any `PostWake`: a values function that pushes one value and returns `-1` makes the parked call raise that value.

---

[← Previous: Tasks and scheduling](tasks-and-scheduling.md) · [Documentation index](README.md) · [Next: Hot reloading →](hot-reloading.md)
