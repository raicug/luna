# Tasks and scheduling

Every script runs as a task: a Luau coroutine owned by the state's scheduler. A script that waits is suspended, not blocked, so one host thread can run many scripts at once. This page covers running source, the scheduler's clock, suspending from native code, the task library, waking from other threads, chunks, and background failures.

```cpp
luna::State state;
luna::RegisterTaskLibrary(state.Bindings());

state.Spawn("for i = 1, 3 do task.wait(1) print(i) end");

for (int frame = 0; frame < 240; ++frame)
  state.Tick(1.0 / 60.0);   // prints 1, 2, 3 over four seconds
```

## The model

- Time is virtual. The scheduler keeps a clock that moves only when the host calls `Tick(dt)`, or when `Execute` moves it forward.
- A task is due when its wake time has passed. `Tick` resumes every due task once.
- A task is parked when it waits for an event instead of a time. Only a `Wake` resumes it. `Await` may run scheduled tasks that produce that wake, and returns pending if other tasks keep running without waking its target.
- Finished tasks are reclaimed automatically, so `TaskSlots()` stays small however many scripts have run.

## Running source

| Call | What it does |
| --- | --- |
| `Execute(source[, name])` | Runs to the end and returns the script's result. Moves the clock forward itself, so a script that waits still finishes. |
| `Execute(source, name, budget)` | The same, under a [`TaskBudget`](resource-budgets.md) |
| `ExecuteFile(path)` | Reads the file and runs it like `Execute`, named by its path. A file that cannot be read is a `Compile` failure saying `cannot read '<path>'`. |
| `Spawn(source[, name])` | Starts a task and returns its handle at its first suspension. The host must call `Tick` for it to continue. Returns 0 if the source does not compile. |
| `SpawnTask(source[, name[, budget]])` | Like `Spawn`, and returns a [`TaskHandle`](async.md#task-handles) that keeps the result |
| `Load(source[, name])` | Compiles once into a `Chunk` that can run many times; see [Chunks](#chunks) |
| `Tick(dt)` | Moves the clock forward by a finite, non-overflowing `dt` and resumes due tasks (subject to an optional resume limit) |
| `Cancel(handle)` | Drops a suspended or waiting task. False if it is already finished or currently executing. |
| `PendingTasks()` | How many tasks are alive |
| `TaskSlots()` | Scheduler entries, finished ones not yet reclaimed included |

The optional name is what errors and tracebacks call the chunk, so a failure reads `boot.luau:3: ...` instead of `luna:3: ...`:

```cpp
const luna::ExecutionResult result = state.Execute(source, "boot.luau");
if (!result)
  std::cerr << result << '\n';   // boot.luau:3: attempt to call a nil value
```

### Execute and the clock

When a script run by `Execute` waits, `Execute` moves the shared clock to the wake time and carries on. Every other task that comes due on the way runs too, so a single `wait(3600)` moves every task's time on by an hour. Infinite or overflowing delays are refused. A synchronous call with an endless series of yields fails at `MaxSynchronousResumes` (10,000 by default), including work in other tasks it resumes. Cancelling the synchronous task returns a cancellation error instead of waiting for that limit. When the host should control time, use `Spawn` and `Tick`.

If the script parks on an event instead, `Execute` returns at once with `IsSuccess()` and `IsPending()` both true: the script has not finished, and a later `Tick` will finish it. A finished script is never pending.

## Suspending from native code

```cpp
registry.Register("wait", [](double seconds) { luna::Suspend(seconds); });
```

`luna::Suspend(seconds)` records a request. When the function returns, the call yields its task, and the scheduler resumes it after `seconds` of virtual time. No thread is blocked and nothing polls. `luna::Suspend()` with no argument yields until the next `Tick`.

| Call | What it does |
| --- | --- |
| `luna::Suspend(seconds)` | Yields until `seconds` of virtual time have passed |
| `luna::SuspendMeasured(seconds)` | The same, and the call returns the seconds that actually passed |
| `luna::WaitForSignal(key)` | Parks the task until `Wake(key)` |
| `state.Wait(key)` | The same, through the state |

### Where a function may wait

Only a task the scheduler runs can yield. Anywhere else the request is refused with an error naming the function:

```text
wait: cannot wait here, because this call is not running in a task that can yield
```

That covers a handler called by the host through `Delegate::Invoke` or `State::Call`, and a getter reached through a metamethod. It is an error rather than a silent no-op so a missing wait never goes unnoticed. A function that asks to wait and then fails does not leave the request behind for the next call.

## Waiting inside a coroutine

A script can make coroutines of its own with `coroutine.wrap` and `coroutine.create`. A native `wait` called inside one suspends that coroutine. The scheduler adopts it the first time it waits: the code that resumed it sees it yield and carries on, and the scheduler resumes it when its time comes.

```lua
local worker = coroutine.wrap(function()
  task.wait(1)
  print("a second later")
end)
worker()             -- returns at once
print("not blocked")
```

An adopted coroutine fails like any task: its error goes to `OnTaskError`. If the script resumes it again itself before the scheduler does, the scheduler sees that it is no longer suspended and lets it go.

## Running a function as a task

`Spawn` starts source text. To start a function with arguments, use a `Delegate`:

```cpp
luna::Delegate<void(double)> handler;
registry.Register("hold", [&](luna::Delegate<void(double)> h) { handler = h; });

handler.Spawn(7.0);             // runs now, until its first wait
handler.Defer(7.0);             // starts at the next Tick
handler.SpawnAfter(2.0, 7.0);   // starts after two seconds
```

Each returns the task handle, or 0 if the delegate is not bound. `Cancel` takes the handle, and `State::Track(handle)` gives a [`TaskHandle`](async.md#task-handles) for it. Unlike `Invoke`, which runs the function to the end on a spare thread, a spawned function is a real task: it can wait, and its failure goes to `OnTaskError`.

## The task library

```cpp
luna::RegisterTaskLibrary(registry);          // task.* and the global aliases
luna::RegisterTaskLibrary(registry, false);   // task.* only
```

| Script call | What it does |
| --- | --- |
| `task.spawn(fn, ...)` | Runs `fn` as a task now, until its first wait. Returns the handle. |
| `task.defer(fn, ...)` | Starts `fn` at the next tick |
| `task.delay(seconds, fn, ...)` | Starts `fn` after `seconds` |
| `task.cancel(handle)` | Drops a task started by any of the above |
| `task.wait(seconds)` | Waits, and returns the seconds that actually passed |
| `wait`, `spawn`, `delay` | The same, as globals. Left out when you pass `false`. |

`task.wait` is `luna::SuspendMeasured`. Use that in your own functions when a script should get the elapsed time back:

```cpp
registry.Register("pause", [](double s) { luna::SuspendMeasured(s); });
// local elapsed = pause(0.5)
```

## Waiting for an event

`Wait(key)` and `Wake(key)` are the primitive that signals and promises are built on. A key is any address the host chooses.

| Call | What it does |
| --- | --- |
| `Wake(key)` | Makes every task parked on `key` due at the next `Tick` |
| `Wake(key, values)` | The same; `values` pushes what each parked call returns |
| `HasWaiters(key)` | Whether any task is parked on `key` |
| `PostWake(key[, values])` | Like `Wake`, and safe from any thread |

```cpp
static int doorOpened;
registry.Register("waitForDoor", [] { luna::WaitForSignal(&doorOpened); });

// later, on the state's thread:
state.Wake(&doorOpened);
```

The `values` function runs on the state's thread when the task resumes. It receives the task's `lua_State *` as a `void *`, pushes values, and returns how many it pushed. Returning `-1` after pushing one value makes the parked call raise that value as an error instead.

## Waking from another thread

`Wake` must run on the state's thread. For work finished elsewhere, `PostWake` queues the wake, and the state applies it at its next `Tick`, or when `Execute` or `Await` runs the scheduler:

```cpp
static int done;
registry.Register("download", [&pool, &state](std::string url) {
  luna::WaitForSignal(&done);
  pool.Run([url, &state] {
    std::string body = Fetch(url);
    state.PostWake(&done, [body](void *vm) {   // from the worker thread
      lua_pushlstring(static_cast<lua_State *>(vm), body.data(), body.size());
      return 1;
    });
  });
});
```

For work that produces a value, a [`Promise`](async.md) does all of this for you.

## Chunks

```cpp
luna::Chunk chunk = state.Load("local n = ... task.wait(0.1) return n", "job");
if (!chunk.IsValid()) { /* Diagnostic() says why */ }

luna::ValuePack args;
args.Append(42);
luna::ExecutionResult first = chunk.Call(args);
```

| Call | What it does |
| --- | --- |
| `IsValid()` | False when the source did not compile |
| `Diagnostic()` | The compile error, or null |
| `Name()` | The chunk name it was loaded with |
| `Call([arguments])` | Runs it on a coroutine of its own until it finishes or first waits. A chunk that waits carries on from `Tick`. |
| `Start([arguments[, budget]])` | Like `Call`, and returns a [`TaskHandle`](async.md#task-handles) |

`Call` can be repeated; each call runs on its own coroutine. A chunk that failed to compile is still a `Chunk`: `Call()` returns the compile error. `Call` does not collect the chunk's return values; `Start` does.

### Handing a chunk to a script

A function can return a `Chunk`. The script receives the compiled function and calls it in its own task, so a `wait` inside it works. This is how `loadstring` is written:

```cpp
registry.Register("loadstring", [&state](std::string source) {
  luna::Chunk chunk = state.Load(source, "loadstring");
  if (!chunk.IsValid())
    throw std::runtime_error(chunk.Diagnostic()->Message());
  return chunk;
});
```

```lua
local f = loadstring("local a, b = ... return a * b")
print(f(6, 7))   --> 42
```

## Modules

`require` and modules have a page of their own: see [Modules](modules.md).

## Failures in background tasks

`Execute` returns its own script's failure. A task nobody is waiting on has nowhere to return one, so `StateOptions::OnTaskError` receives it:

```cpp
luna::StateOptions options;
options.OnTaskError = [](const luna::TaskFailure &failure) {
  std::fprintf(stderr, "task %llu: %s\n",
               (unsigned long long)failure.Task, failure.Error.Where().c_str());
};
luna::State state(options);
```

It is called for a `Spawn` that fails on its first run, a task that fails after `Tick` resumed it, and a task `Execute` ran on the way. `TaskFailure::Task` is the handle, or 0 when the source did not compile and no task was made. The handler runs on the thread running the scheduler and may call back into the state. An exception it throws is swallowed. A task with a `TaskHandle` reports its failure through the handle as well.

## Re-entrancy

A native function may start a task (`Spawn`), run source (`Execute`, `Chunk::Call`) or tick the scheduler. The scheduler saves and restores its bookkeeping around every resume, never resumes a task that is already running, and never reclaims an entry a running loop still uses, so the outer task is not disturbed:

```cpp
registry.Register("spawn", [](luna::ArgumentPack args) {
  luna::State *host = luna::StateFromVM(args.GetVM());
  (void)host->Spawn(std::string(args.View(0).AsString()));
});
// spawn("...") followed by wait(1) in the caller still waits
```

## Running out of memory

Making a task and compiling into it can run out of memory when `MemoryLimitBytes` is set. `Execute`, `Spawn`, `Load` and `Chunk::Call` report that as a failed result (or 0, or an invalid chunk) instead of throwing.

---

[← Previous: Object handles](object-handles.md) · [Documentation index](README.md) · [Next: Async tasks and promises →](async.md)
