# Safety and limits

This page covers the ways to stop or contain a script: interrupting it from any thread, a per-resume instruction budget, a memory ceiling, removing unsafe libraries, sandboxing the globals, and the protections luna puts on what you registered. To limit one script rather than the whole state, see [Resource budgets](resource-budgets.md).

```cpp
luna::StateOptions options;
options.InstructionBudget = 50'000'000;   // per resume
options.MemoryLimitBytes = 64u << 20;     // 64 MiB
options.StripUnsafeLibs = true;
options.Sandbox = true;
luna::State state(options);
```

## Interrupting a script

```cpp
state.RequestInterrupt("stopped by the host");   // safe from any thread
```

Luau calls an interrupt hook at every safepoint: loop back edges, calls and returns. luna's hook raises the host's reason as an error, so the script stops at its next safepoint, even inside `while true do end`. No budget or option is needed.

```cpp
std::thread watchdog([&] {
  std::this_thread::sleep_for(std::chrono::seconds(2));
  state.RequestInterrupt("took too long");
});
const luna::ExecutionResult result = state.Execute(source);   // returns, interrupted
watchdog.join();
```

The result's category is `ErrorCategory::Interrupted`, `IsInterrupted()` is true, and its message is the reason you gave.

| Call | What it does |
| --- | --- |
| `RequestInterrupt(reason)` | Stops the running script at its next safepoint. Safe from any thread. |
| `ClearInterrupt()` | Lets scripts run again |
| `IsInterruptPending()` | Whether a request is still in force |

An interrupt stays in force until `ClearInterrupt()`. Until then every script stops at its first safepoint, and `Execute`, `Chunk::Call`, `State::Call` and `ReloadModule` refuse to start.

A script that never reaches a safepoint (straight-line code with no loop and no call) cannot be interrupted, but it cannot run for long either. A native function is not interrupted while it runs; the script stops when it returns.

## The instruction budget

```cpp
options.InstructionBudget = 50'000'000;
```

The budget counts safepoints with the same hook. A script that uses them all stops with `instruction budget exhausted` and `ErrorCategory::Interrupted`. The count starts again on each resume, so a script that yields gets a fresh budget each time. A long-lived task is not stopped for living long, only for one slice that runs too long.

The budget also applies to `State::Call` and `Delegate::Invoke`, with a fresh count for each independent host call. When either is called from a running script, it shares that script's remaining count rather than resetting it. An `Invoke` that exhausts its budget returns a failed `DelegateCallResult` (or `DelegateReturn`) whose diagnostic contains `instruction budget exhausted`. A budget failure is cleared after the outermost call ends, but a host `RequestInterrupt` remains pending until explicitly cleared.

It is off by default (0). On, it costs one counter decrement per safepoint.

## Scheduler limits

`StateOptions::MaxPendingTasks` limits live scheduler tasks, including tasks that are waiting or running. At the limit, a new task is refused. `StateOptions::MaxResumesPerTick` limits how many due tasks a call to `Tick` resumes directly; the next tick continues from where it left off. Both default to zero (unlimited).

`StateOptions::MaxSynchronousResumes` limits the total task resumes performed during one synchronous `Execute`, `Chunk::Call` or `ReloadModule`, including other due and immediately spawned tasks. This prevents an endless `wait(0)` loop or a chain of other tasks from occupying the host thread forever. `Await` returns pending if it reaches this limit. The default is 10,000; zero disables it. Combine these options with task instruction and memory budgets if scripts are untrusted.

## Host-side value conversion limits

`StateOptions::MaxConversionBytes` and `MaxConversionValues` bound the approximate bytes and number of value nodes converted between Luau and host-owned `OwnedValue` data, independently of Luau's allocator. They default to 64 MiB and 65,536 values per conversion. Set either to zero to disable its limit. Shared subtables are converted once. By default, cycles and tables deeper than 32 levels are represented as empty at the cutoff. Set `StateOptions::StrictValueConversion = true` to reject these cases instead, returning a diagnostic rather than silently truncating data. A conversion that exceeds the memory or element limits also fails with a diagnostic.

## Module and encoded output limits

`StateOptions::MaxModuleSourceBytes` rejects source returned by a custom module loader when it is larger than the configured number of bytes. `MaxLoadedModules` caps how many distinct successfully loaded modules may be cached. Both default to zero (unlimited). Files read by `DirectoryLoader`, `DirectoryResolver` and `ModuleWatcher` have an independent configurable 8 MiB default cap, applied before allocating the file buffer. Set the file-loader limit to zero to disable it.

`SerializeOptions::MaxEncodeBytes` and `MaxJsonOutputBytes` cap binary and JSON output bytes, including escape expansion. Both default to zero (unlimited), and apply to the script serialization library when passed to `RegisterSerialization`.

## The memory limit

```cpp
options.MemoryLimitBytes = 64u << 20;
```

A ceiling on everything the VM allocates. An allocation past it fails with Luau's `not enough memory`, as an ordinary error a script can catch with `pcall`, and the state stays usable.

The limit holds everywhere:

- Making a task and compiling into it (`Execute`, `Spawn`, `Load`, `Chunk::Call`) report the failure as a result.
- A registration that runs out of memory is rolled back and reported as a failed `RegistrationResult`. While luna rolls it back, it lifts the limit, then puts it back and collects what the failed attempt made.

Leave room above what the state needs to start and run. A state filled to its limit has nothing left to make a task with. `state.MemoryUsed()` reports the bytes the VM holds.

## Removing libraries

```cpp
options.StripUnsafeLibs = true;
```

Sets `io`, `package` and `debug` to `nil`. `os` stays, because Luau's `os` only has `clock`, `time`, `date` and `difftime`.

## Sandboxing

`state.Sandbox()` makes the globals and the standard library read-only. Do it after every registration, because registering writes globals and is refused once they are locked. `StateOptions::Sandbox` sandboxes from the start and still lets the host register. See [State and lifetime](state-and-lifetime.md#sandboxing).

```cpp
registry.Register("Seven", [] { return 7.0; });
state.Sandbox();
state.Execute("_G.Injected = 1");     // an error
registry.Register("Late", [] {});      // refused: ...register before sandboxing
```

A sandboxed script cannot set globals at all. With `StateOptions::IsolateGlobals` as well, each script's globals go into a table of its own; see [State pooling](state-pooling.md).

## Locked bindings

A script can reach the tables behind what you registered, so luna locks them:

| What | Protection |
| --- | --- |
| A class's metatable | `getmetatable(instance)` returns `The metatable is locked`, never the table |
| The class table (`Studio.Sprite`) and the tables behind it | Read-only |
| Enum tables and enumerators | Read-only |

The host can still extend a class in a later commit; luna lifts the lock while it writes and restores it. Namespace tables are covered by sandboxing, not by this.

## Modules

`require` only exists once the host installs it, and it only finds what the loader or resolver returns. `DirectoryLoader` and `DirectoryResolver` refuse absolute paths, backslashes and names that climb out of their root. See [Modules](modules.md).

## Borrowed pointers

A script that keeps a borrowed instance can outlive the object it points at. `ClassBuilder::BorrowedFrom(handle)` ties every borrowed instance of a class to a `LifetimeHandle`, and `handle.Invalidate()` makes them fail with `the instance is no longer available`. A [`Handle<T>`](object-handles.md) does the same for one object. See [Classes and userdata](classes-and-userdata.md#ownership).

## Type confusion

A class-typed parameter never accepts an instance of another class, and never accepts anything if its class is not registered. luna refuses a registration that names a class that is not registered, because each class-typed parameter is resolved when the function is linked.

## Misspelt members

By default a class returns `nil` for a member it does not have. With `StrictMembers` it raises an error naming the member and the class, which catches a typo where it is written:

```cpp
options.StrictMembers = true;
```

## What is not protected

- A `State` is not thread-safe beyond the calls listed in [State and lifetime](state-and-lifetime.md#threads).
- A script can use as much CPU as the native functions it calls.
- Two scripts in one state share globals, unless the state is sandboxed or uses `IsolateGlobals`.

---

[← Previous: State pooling](state-pooling.md) · [Documentation index](README.md) · [Next: Resource budgets →](resource-budgets.md)
