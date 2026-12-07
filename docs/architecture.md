# Architecture

This page describes how luna is built behind its public headers: the layers and files, what happens during a call and during a commit, the class model, the scheduler, and how the opt-in tools hook in. Read it when you are changing the library, or when you want to know why something behaves the way it does.

## Layers

```text
 your code
    |   #include <luna/luna.hpp>
    v
 public headers (include/luna/)   fwd, value, convert, bound, state, signal,
    |                             async, handle, serialize, pool, stats, debug
    |   templates: codecs, Callable, builders, Delegate, Signal, Promise, Handle
    v
 src/                             registry, model, userdata, convert, state,
    |                             docs, signals, tasklib, stats, debug, async,
    |                             serialize, pool
    |   knows about Luau; not public API
    v
 Luau (VM and compiler)
```

The boundary rule: no public declaration names a Luau type, except `lua_State *` inside codec templates. `convert.hpp` includes `lua.h` for those codecs. `tests/boundary.cpp` compiles each public header on its own to keep this true.

## Files

| File | Holds |
| --- | --- |
| `fwd.hpp` | Ids, results, diagnostics, `Symbol`, `SymbolType`, `LifetimeHandle`, `OwnershipPolicy`, `ClassOperator` |
| `value.hpp` | `Value`, `OwnedValue`, `ValuePack`, `ArgumentPack` |
| `convert.hpp` | The codec: `ReadValue`, `WriteValue`, `AcceptValue`, and the instance layout |
| `bound.hpp` | `Callable`, `Target`, `Delegate`, the builders and `BindingRegistry` |
| `state.hpp` | `State`, `StateOptions`, `Chunk`, `ReflectionSnapshot`, `TaskHandle`, `TaskBudget`, module loaders and resolvers, `ModuleWatcher` |
| `signal.hpp` | `Signal`, `Connection`, `FireReport`, `RegisterSignal`, `ScriptSignal` |
| `async.hpp` | `Promise`, `Async`, `FromFuture`, and the codec that makes a returned promise wait |
| `handle.hpp` | `Handle<T>` and its codec |
| `serialize.hpp` | `Serialize`, `Deserialize`, `ToJson`, `FromJson`, `RegisterSerialization` |
| `pool.hpp` | `StatePool`, `StatePoolOptions` |
| `stats.hpp` | `RuntimeStatistics`, `CallStatistic`, `ProfilerOptions`, `ProfileReport` |
| `debug.hpp` | `Debugger`, `PausedScript`, `Breakpoint`, `StackFrame`, `DebugVariable` |
| `src/runtime.hpp` | `Runtime`: the VM, the scheduler, the memory arena, the mailbox, and pointers to the opt-in tools |
| `src/model.*` | `Model`: classes, symbols and their types, overload lists, and the undo log |
| `src/registry.cpp` | `Commit`: checking, linking, rolling back |
| `src/userdata.cpp` | Instances, the metamethods behind a class, handle instances and interning |
| `src/convert.cpp` | `OwnedValue` and `ArgumentPack` |
| `src/state.cpp` | The scheduler, `Chunk`, the interrupt hook, guarded calls, host access, modules, resolvers, task handles, budgets and `Reset` |
| `src/docs.cpp` | `.d.luau` generation |
| `src/signals.cpp` | `ScriptSignal` and `RegisterScriptSignals` |
| `src/tasklib.cpp` | `RegisterTaskLibrary` |
| `src/async.cpp` | Promise settling and waiting |
| `src/serialize.cpp` | The binary form and JSON |
| `src/pool.cpp` | `StatePool` |
| `src/stats.cpp` | `Statistics`, call statistics and the profiler |
| `src/debug.cpp` | The debugger |

## A call, from start to end

`Add(2, 3)` from a script:

1. Luau calls `CallableTrampoline`, a C closure whose one upvalue is a userdata holding the `Callable`. The callable's header names the function that runs it, here `Callable<F, double, double, double>::Dispatch`.
2. `Dispatch` runs `InvokeCall` inside a `try`. Each parameter is read by `ReadSlot<A>` at its position, using the class ids resolved when the callable was linked. A bad argument sets an error string.
3. The stored callable runs. A `Callable` keeps the lambda, function pointer or member pointer wrapper itself, not a `std::function`, so a lambda body can be inlined into `Dispatch`. `WriteReturn` pushes the result: a pair or tuple becomes several values, a class by value is moved into new userdata, a reference is borrowed.
4. If the callable called `luna::Suspend`, `Dispatch` checks that the call is in a coroutine that can yield, lets `CompleteSuspension` record when the task wakes, and returns `lua_yield`.
5. An exception or an argument error becomes a `luaL_error` carrying the function's name. The suspension request is cleared first, so it cannot leak into the next call.

A member read, `s.Width`, goes through the class's `__index` closure. Its upvalues are the members table, the class name and an optional fallback. A method is stored as a closure. A property or field is stored as a bare callable, so `__index` reads its function pointer from the userdata header and calls it in place.

A method call, `s:Resize(2)`, goes through `__namecall` instead, saving the `__index` call and the closure call. `ClassNamecall` looks the method up in `ClassInfo::Methods`, keyed by the address of the interned name `lua_namecallatom` reports, and runs it in place on the script's stack. The map holds bound callables, overload sets and plain C functions such as `IsA`. It is rebuilt the first time it is used after the model's generation changes, which happens on every commit, rollback and call statistics switch. Every context it has held stays anchored in a table per class, so a method replaced while it runs is not collected under it. A name that is not in the map is looked up through `__index` and called with `lua_call`; such a call cannot yield.

## The class model

A registered class has four tables in the VM:

| Table | Reached by | Holds |
| --- | --- | --- |
| Metatable | `getmetatable`, which is locked | `__index`, `__newindex`, `__type`, `__metatable` and the operators |
| Members | the `__index` upvalue | Methods, property and field getters, `IsA` |
| Setters | the `__newindex` upvalue | Property and field setters |
| Public table | `Studio.Sprite` | Factories, static methods, constants |

Each is pinned in the registry by a reference held in `ClassInfo`, which also stores the class id, the base id and offset, the aliases, the lifetime control, and, for an interned class, a weak table from object address to instance. A class id is a dense `uint32` from a counter; `ClassIdForToken` maps a type token (`&TypeToken<T>`) to it.

An instance is a userdata holding an `Object`:

| Field | Meaning |
| --- | --- |
| `Magic` | Marks luna's own userdata, so a foreign one is never misread |
| `ClassId` | The instance's class |
| `Tag` | `Owned`, `Shared` or `Borrowed` |
| `Pointer` | The object |
| `Destroy` | How to destroy an owned object |
| `Control` | The `LifetimeHandle` control block of a borrowed object |
| `Shared` | A `shared_ptr<void>` kept in place: the object for a shared instance, the control block for a handle's instance |

Reading an instance checks `Magic`, the class and, for a borrowed one, `Control->Alive`. A derived instance passed where a base is expected goes through `Model::RebaseTo`, which adds each class's base offset along the chain. Inheritance copies the base's members, setters and metamethods into the derived class's tables at commit, skipping names the derived class has itself.

## Registration

`Commit(Runtime &, Batch &&)` is the only place the VM and the model change. It runs in four steps:

1. Check. Pure functions over the staged batch check names, duplicates, enum aliases, each callable's classes, name and type clashes, member kind clashes, and that no namespace path runs into a global that is not a table. Nothing has been written.
2. Mark. `Model::Mark()` records the sizes of the symbol list, the class list and the lifetimes.
3. Link, under a guard. The batch is linked inside `RunGuarded`, a `lua_pcall` through a closure made when the state was created, so even setting up the call cannot run out of memory. Class tables are unlocked first, and with `StateOptions::Sandbox` so are the globals and the tables directly in them. Linking makes classes, installs members, operators and constants, links functions, constants and enums, and last runs `RegisterValue` factories. Every write is logged: before a table slot changes, `RememberSlot` records what was there, and the model logs overload lists, symbol edits, base edges, aliases, namespaces and lifetimes.
4. Seal or roll back. On success the log is dropped. On a failure, a Luau error or an ordinary one such as a factory that returns nothing, the log is replayed newest first: slots restored, symbols and overload lists cut back, classes the batch made removed. The memory limit is lifted while this runs, and a full collection follows. Then the class tables are locked again, and a sandboxed state is sandboxed again, after a success and after a rollback alike.

A Luau error inside the guard comes back as `registration failed: ...`, so `Commit` never throws.

## Callables and overloads

`MakeCall` turns any callable into a `Target`: a function that pushes a closure, one that makes the bare callable, the function that runs it, an `Accept` test for overloads, the arity, the required count, the class tokens in the signature, and `Describe`, which writes the signature as Luau types when reflection asks for it.

Every callable pushed into a state is put on the runtime's list of callables, through `Prev` and `Next` in its `CallableHeader`, and takes itself off when it is collected. Call statistics walk that list: each header's function pointer is swapped for a counting one and the original kept beside it, and switching off puts it back. The trampoline, `__index`, `__namecall` and overload sets all call through the header, so they all see the swap.

Registering a name a second time builds an overload set: one closure whose upvalues are the candidates, which keep them alive. `OverloadThunk` calls each candidate's `Accept` in order and runs the first that passes, through the candidate's header. `Accept` is `AcceptValue`, the strict test that never converts or changes the stack.

## The scheduler

`Runtime` holds a `std::vector<Task>` in handle order: a task is appended with the next handle, and compacting keeps the order. A `Task` is a coroutine, its registry reference, a wake time, an optional wait key, an optional `Resume` function that pushes values for a `Wake`, and optionally a `TaskRecord` and a `BudgetState`.

- `NextDue` is a lower bound on every live task's wake time. Writing a wake time lowers it, and `PumpDue`, the walk `Tick` and `Execute` share, recomputes it. A pass with the clock below it skips the walk.
- `WaitCounts` counts the live tasks parked on each wait key, so `HasWaiters` is a lookup and `Wake` stops once it has found them all.
- `Cancel` finds a handle by binary search.
- `ResumeTask` saves `HasRunning`, `RunningIndex`, the budget counter and the active budget, resumes, and restores them, so a nested `Spawn`, `Execute` or `Chunk::Call` leaves the outer task alone. It marks the task `Running` so a nested pass cannot resume it.
- Nothing holds a reference into the vector across a resume, because a script can start tasks and grow it. `PumpScope` counts active scheduler loops, and `CompactTasks` reclaims finished entries only when that count is zero.
- `CompleteSuspension` turns a `Suspend` or `Wait` request into a wake time or a wait key on the task that owns the yielding coroutine. A coroutine the script made has no task yet, so `Adopt` pins it and adds one.
- `StartTask` is the one way a function becomes a task. It makes the coroutine under the guard, lets the caller push the function and arguments, and either runs it to its first yield or leaves it for a `Tick`. `Delegate::Spawn` and `task.spawn` both use it.
- A values function that returns -1 makes `ResumeTask` resume with `lua_resumeerror`, so the parked call raises the value pushed. Promise rejections use this.
- `PostWake` queues a wake in the `Mailbox`, a shared object behind a mutex. `DrainInbox` applies the queue on the state's thread at the start of `Tick` and of each `Execute` or `Await` pass. A promise holds the mailbox too, so settling it after the state is gone posts into a closed mailbox and nothing happens.
- A task with a `TaskRecord` has its outcome written there as it finishes, its return values read off the finished coroutine's stack. `ReleaseTask` marks a record still running as cancelled.
- When a debugger breaks out of the interpreter to change how it steps, `lua_resume` returns `LUA_BREAK`, and `ResumeTask` resumes the task again at once.

## The interrupt hook

`lua_Callbacks::interrupt` is installed only when needed: at construction when `InstructionBudget` is set, otherwise on the first `RequestInterrupt`, `StartProfiler`, `Debugger::RequestPause` or budgeted task. At each safepoint the hook ignores collector steps, counts the state's budget, checks the stop flag, counts the running task's budget, and raises the reason with `lua_error` if any of them says stop. With nothing to stop, it takes a profiler sample when one is due and serves a debugger's pause request; each is a null check when unused.

`DisarmInterruptIfIdle` removes the hook when the profiler stops, a pause is served or the last budgeted task ends, if nothing else needs it. It then checks the stop flag again, so a `RequestInterrupt` from another thread at the same moment is not lost.

## Budgets

A `TaskBudget` becomes a `BudgetState` shared by every task it covers. `StartTask` and `Adopt` hand the running task's budget to the tasks it makes when `Inherit` is set. `ResumeTask` makes the resumed task's budget the active one, and the hook counts safepoints against it and compares the bytes charged to its Luau memory category (set with `lua_setmemcat` on the task's thread) with the limit.

## Modules

`require` is Luau code, compiled once when the first loader is set. It closes over a host `load` function, a cache table and a table of modules being loaded, which the host also holds, so `ReloadModule`, `UnloadModule`, `LoadedModules` and `Reset` can reach them. The same chunk returns `reload` and a second `require` that resolves names first; the global is whichever one fits the loader that is set, so a state without a resolver runs the plain one. A module body runs as an ordinary call in the requiring task, so it can wait.

## The script environment

With `IsolateGlobals`, the runtime holds a table whose metatable reads through to the real globals. Every thread made for a script gets it as its globals before its source is compiled, so a chunk's global writes land there. Host `Get`, `Set` and `Call` start their path there too. `Reset` replaces the table.

## The debugger

A `DebugCore` exists only after `State::Debug()`. While it does, chunks are compiled at debug level 2, and each loaded chunk's function is recorded in a weak-keyed table so `lua_breakpoint` can patch it when a breakpoint is set, then or later. The `debugbreak` and `debugstep` callbacks are installed with it; they cost nothing until a patched instruction or a single-stepping thread calls them. A pause runs the host's handler inside the hook. Reading frames, locals and upvalues, and evaluating, run in a protected call on the paused thread, so a failure comes back as text.

## Delegates

A `Delegate` stores the state's main thread and a registry reference, not the coroutine that captured the function. `Invoke` takes a thread from `AcquireCallThread`: the state's one spare thread when no other invoke holds it, otherwise a new thread anchored on the main stack. It pushes the function and arguments, calls with `lua_pcall`, and `ReleaseCallThread` empties the thread and frees the spare on every way out. This is why a delegate keeps working after the task that registered it has ended.

## Guarded calls

`RunGuarded(runtime, work, failure)` runs `work` under `lua_pcall` on the main thread through a closure made when the state was created. It is used for linking, rolling back, making a task and compiling into it, and host access. A Luau error or a marshalling error comes back as text.

## Symbols

`Model` keeps its symbol entries, indexed by qualified name, behind a mutex. Each entry records how to describe its type, not the type itself. `Snapshot()` builds an immutable list, working out the types and resolving class names, which `ReflectionSnapshot` and `SymbolRange` share; it is cached until a symbol changes. `docs.cpp` renders that list.

## What was left out on purpose

| Left out | Why |
| --- | --- |
| Content-hashed 256-bit type and symbol ids | A dense counter is enough; nothing stores an id |
| A separate description of each type | The codec is templates, so there is no second description to keep in step |
| `Freeze` and generation-keyed caches beyond the method map | Luau's own tables are the lookup, and a `vector` indexes by slot |
| Tracking which module requires which | `ReloadModule` and `UnloadModule` cover editing a running program |
| Returning `std::future` directly | A blocking `get()` cannot be waited on without a thread; `FromFuture` makes that thread explicit and returns a `Promise` |
| `ReturnPack`, `ExecutionPolicy` | `ValuePack` and `StateOptions` cover them |
| Annotation macros | Everything is declared through builders |
| Structural type conversion | A type is a scalar, a string, a container or a registered class |
| Fault-injection hooks in the library | The tests cause real failures |

---

[← Previous: Performance](performance.md) · [Documentation index](README.md) · [Next: Testing and contributing →](testing-and-contributing.md)
