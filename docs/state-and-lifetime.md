# State and lifetime

A `luna::State` owns one Luau VM, the record of everything registered into it, and a task scheduler. This page covers its options, every call it offers, what moving or destroying it does to the objects around it, and which calls are safe from other threads.

## Making a state

```cpp
luna::State state;                    // default options

luna::StateOptions options;
options.MemoryLimitBytes = 64u << 20;
options.StrictMembers = true;
luna::State limited(options);

if (!limited.IsReady()) { /* the VM could not be made */ }
```

`IsReady()` is false only when the VM could not be made, or for a state that has been moved from. Every call on a state that is not ready returns a failed result, a null handle or an empty value. None of them crash.

## Options

```cpp
struct StateOptions {
  std::uint64_t InstructionBudget = 0;
  std::size_t MemoryLimitBytes = 0;
  bool StripUnsafeLibs = false;
  bool StrictMembers = false;
  bool Sandbox = false;
  bool IsolateGlobals = false;
  std::function<void(const TaskFailure &)> OnTaskError;
};
```

| Option | Default | Meaning |
| --- | --- | --- |
| `InstructionBudget` | 0, none | Safepoints (loop iterations and calls) a script may use per resume. Going over fails it with `instruction budget exhausted`. See [Safety and limits](safety-and-limits.md#the-instruction-budget). |
| `MemoryLimitBytes` | 0, none | A ceiling on everything the VM allocates. An allocation past it fails with `not enough memory`, and the state stays usable. |
| `StripUnsafeLibs` | `false` | Removes `io`, `package` and `debug`. |
| `StrictMembers` | `false` | Reading a member a class does not have raises `X is not a valid member of Y` instead of returning `nil`. |
| `Sandbox` | `false` | Makes the globals and the standard library read-only to scripts from the start, while the host can still register. See [Sandboxing](#sandboxing). |
| `IsolateGlobals` | `false` | Globals that scripts set go into a table of their own instead of the real globals. `Reset()` starts a new one. See [State pooling](state-pooling.md). |
| `OnTaskError` | none | Receives the failures of tasks nobody is waiting on. See [Tasks and scheduling](tasks-and-scheduling.md#failures-in-background-tasks). |

`state.Options()` returns the options a state was made with.

## What a state offers

Each call is described on the page linked beside it.

| Area | Calls | Page |
| --- | --- | --- |
| Registering | `Bindings()`, `Sandbox()`, `LockConfiguration()` | [Registering functions](registering-functions.md) |
| Running source | `Execute`, `ExecuteFile`, `Load`, `Spawn`, `SpawnTask` | [Tasks and scheduling](tasks-and-scheduling.md) |
| The scheduler | `Tick`, `Cancel`, `PendingTasks`, `TaskSlots`, `Wait`, `Wake`, `PostWake`, `HasWaiters` | [Tasks and scheduling](tasks-and-scheduling.md) |
| Task handles | `Track`, `Await` | [Async tasks and promises](async.md) |
| Host access | `Get`, `Set`, `Call` | [Reading and calling from the host](reading-and-calling-from-the-host.md) |
| Modules | `SetModuleLoader`, `SetModuleResolver`, `ReloadModule`, `UnloadModule`, `LoadedModules` | [Modules](modules.md) |
| Starting over | `Reset` | [State pooling](state-pooling.md) |
| Limits | `RequestInterrupt`, `ClearInterrupt`, `IsInterruptPending`, `MemoryUsed` | [Safety and limits](safety-and-limits.md) |
| Budgets | `SetTaskBudget`, `UsageOf` | [Resource budgets](resource-budgets.md) |
| Reflection | `Symbols`, `Reflection`, `Definitions` | [Reflection and definitions](reflection-and-definitions.md) |
| Statistics | `Statistics`, `CollectGarbage`, `EnableCallStatistics`, `CallStatistics`, `StartProfiler`, `StopProfiler` | [Statistics and profiling](statistics-and-profiling.md) |
| Debugging | `Debug` | [Debugging](debugging.md) |

## Moving

`State` can be moved and not copied. Moving hands over the VM, the registrations and the scheduler. The moved-from state reports `IsReady() == false`.

Objects taken from a state before a move keep working after it, because they hold the state's internal runtime, which a move does not relocate:

| Taken before the move | After the move |
| --- | --- |
| `BindingRegistry` from `Bindings()` | Registers into the state that now owns the VM. `Owner()` returns that state. |
| `Signal` attached with `Attach(state)` | Still wakes its waiters |
| `Chunk` from `Load()` | Still callable |
| `Delegate`, `TaskHandle`, `Debugger`, `Promise` | Work as before |

## Destroying

Destroying a state closes the VM. Objects that outlive it notice, rather than crash:

| Outlives the state | What it does |
| --- | --- |
| `BindingRegistry` | Registrations fail with `the state is gone`. `Owner()` returns `nullptr`. |
| `Signal` | `Fire` still runs host handlers. There is nothing to wake. `AttachedState()` returns `nullptr`. |
| `Chunk` | `Call()` fails with `the owning state is gone`. |
| `Delegate` | `IsBound()` is false. `Invoke` fails. |
| `ReflectionSnapshot` | Stays readable. It owns its strings. |
| `TaskHandle` | Stays readable. A task still running when the state went keeps `Running`, and `Cancel()` returns false. |
| `Promise` | `Resolve` and `Reject` still work. There is nobody to wake. |
| `Debugger` | `IsValid()` is false and every call does nothing. |

A `Delegate` releases the function it holds when its last copy is destroyed, and that has to happen on the thread that owns the state. Release delegates before the state, or on the same thread.

## Threads

A `State` does no locking of its own. Use it from one thread at a time, usually the thread that made it. These calls are the exceptions:

| Call | From another thread |
| --- | --- |
| `RequestInterrupt`, `ClearInterrupt`, `IsInterruptPending` | Safe |
| `PostWake` | Safe. The wake is applied on the state's thread at its next `Tick`. |
| `Promise::Resolve`, `Promise::Reject` | Safe, the same way |
| `Debugger::RequestPause` | Safe while the debugger is attached |
| `Symbols`, `Reflection`, `Definitions` | Safe, even while another thread commits |
| A `ReflectionSnapshot` or `SymbolRange` already taken | Safe: it does not change |
| A `TaskHandle` | Readable once `IsDone()` is true |

To run scripts on several threads at once, give each thread its own state. A [`StatePool`](state-pooling.md) hands states out to threads and takes them back. To run many scripts on one thread, let the scheduler interleave them as coroutines; see [Tasks and scheduling](tasks-and-scheduling.md).

## Sandboxing

```cpp
state.Sandbox();
```

`Sandbox()` calls Luau's `luaL_sandbox`: the globals and the standard library tables become read-only, and scripts can no longer add globals. Registering writes globals too, so register everything first and sandbox last. A commit after `Sandbox()` is refused with a message saying so.

To sandbox from the start and keep registering, use the option:

```cpp
luna::StateOptions options;
options.Sandbox = true;
luna::State state(options);
state.Bindings().Register("Late", [] {});   // still accepted
```

Each commit unlocks the globals and the tables directly in them, links, and runs `luaL_sandbox` again, whether it succeeded or not. `SetModuleLoader` and `SetModuleResolver` work the same way.

One thing to know: in a sandboxed state Luau looks up a script's globals when the chunk is loaded. A global added later is still found, but a `Chunk` loaded before a commit that replaced a global (adding an overload to a function, for example) keeps calling the old one. Load it again after such a commit.

With `Sandbox` on, scripts cannot set globals at all. Add `IsolateGlobals` to give each script globals of its own instead.

## Reaching the state from a function

A bound function sometimes needs the state that is running it, to spawn a task or wake a waiter. `luna::StateFromVM` gets it from an `ArgumentPack`:

```cpp
registry.Register("spawn", [](luna::ArgumentPack args) {
  luna::State *host = luna::StateFromVM(args.GetVM());
  (void)host->Spawn(std::string(args.View(0).AsString()));
});
```

Starting a task from inside a task is safe; the scheduler saves and restores its bookkeeping around every resume.

---

[← Previous: Getting started](getting-started.md) · [Documentation index](README.md) · [Next: Registering functions →](registering-functions.md)
