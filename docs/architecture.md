# Architecture

How luna is put together behind the public headers. Read this when you are changing the library, or when you want to know why something behaves the way it does.

## Layers

```text
 your code
    │   #include <luna/luna.hpp>
    ▼
 public headers (include/luna/)        fwd · value · convert · bound · state · signal
    │   templates: codecs, Callable, builders, Delegate, Signal
    ▼
 src/                                   registry · model · userdata · convert · state · docs
    │   Luau-aware, not public API
    ▼
 Luau (VM + Compiler)
```

| File | Owns |
| --- | --- |
| `fwd.hpp` | Ids, results, diagnostics, `Symbol`, `LifetimeHandle`, `OwnershipPolicy`, `ClassOperator` |
| `value.hpp` | `Value`, `OwnedValue`, `ValuePack`, `ArgumentPack` |
| `convert.hpp` | The codec: `ReadValue`, `WriteValue`, `AcceptValue`, the object layout |
| `bound.hpp` | `Callable`, `Target`, `Delegate`, the builders and `BindingRegistry` |
| `state.hpp` | `State`, `StateOptions`, `Chunk`, `ReflectionSnapshot`, `TaskHandle`, `ModuleWatcher` |
| `signal.hpp` | `Signal`, `Connection`, `FireReport`, `RegisterSignal` |
| `stats.hpp` | `RuntimeStatistics`, `CallStatistic`, `ProfilerOptions`, `ProfileReport` |
| `debug.hpp` | `Debugger`, `PausedScript`, `Breakpoint`, `StackFrame`, `DebugVariable` |
| `async.hpp` | `Promise`, `Async`, `FromFuture`, and the codec that makes a returned promise wait |
| `handle.hpp` | `Handle<T>` and its codec |
| `serialize.hpp` | `Serialize`, `Deserialize`, `ToJson`, `FromJson`, `RegisterSerialization` |
| `pool.hpp` | `StatePool`, `StatePoolOptions` |
| `src/runtime.hpp` | `Runtime`: the VM, scheduler, memory arena and guard |
| `src/model.*` | `Model`: classes, symbols, overload lists and the undo log |
| `src/registry.cpp` | `Commit`: validation, linking, rollback |
| `src/userdata.cpp` | Instances and the metamethods behind a class |
| `src/convert.cpp` | `OwnedValue` and `ArgumentPack` implementations |
| `src/state.cpp` | The scheduler, `Chunk`, hooks and the guarded call |
| `src/state.cpp` (modules) | `SetModuleLoader`, `DirectoryLoader`, `ReloadModule`, `ModuleWatcher`: `require` and `reload` are Luau closures over a host `load` function and a cache table the host also holds, so a module body runs in the requiring task |
| `src/state.cpp` (task handles) | `TaskRecord`, `SpawnTask`, `Track`, `Await`, `Chunk::Start` |
| `src/stats.cpp` | `Statistics`, call statistics (the callable list and the counting thunk), the profiler |
| `src/debug.cpp` | The debugger: chunk tracking, breakpoints, the hooks, stepping, `PausedScript` |
| `src/async.cpp` | `PromiseCore`: settling, awaiting, the wake a settle posts |
| `src/state.cpp` (budgets, resolvers, reset) | `BudgetState`, `TaskBudget` checks, `DirectoryResolver` and friends, `Reset`, the script environment |
| `src/userdata.cpp` (handles) | Handle instances and interning: weak tables from control block or pointer to instance |
| `src/serialize.cpp` | The binary form and JSON, for `OwnedValue` and straight from the Luau stack |
| `src/pool.cpp` | `StatePool` |
| `src/tasklib.cpp` | `RegisterTaskLibrary`: `task.*` on top of `StartTask` |
| `src/signals.cpp` | `ScriptSignal`, `ScriptConnection`, `RegisterScriptSignals` |
| `src/docs.cpp` | `.d.luau` generation from the symbols' types |

The boundary rule: nothing a consumer includes names a Luau *type* in its own declarations except through `lua_State *` in codec templates. `tests/boundary.cpp` compiles each public header alone to enforce that.

## A call, end to end

`Add(2, 3)` from a script:

1. Luau calls the closure `CallableTrampoline`. Its one upvalue is a userdata holding the `Callable`, whose header names the thunk to run, here `Callable<F, double, double, double>::Dispatch`.
2. `Dispatch` runs `InvokeCall` inside a `try`. Each parameter is read by `ReadSlot<A>` at its stack position, using the class ids resolved when the callable was linked. A bad argument sets an error string.
3. The stored callable runs. A `Callable` keeps the lambda, function pointer or member-pointer wrapper itself as `F`, not a `std::function`, so a lambda body can be inlined into `Dispatch`. `CallAndWrite` pushes its return with `WriteReturn`: a pair or tuple becomes several values, a class by value is moved into new userdata, a reference is borrowed.
4. If the callable called `luna::Suspend`, `SuspensionRequested` is set. `Dispatch` checks that the call is in a yieldable coroutine, lets `CompleteSuspension` record when the task wakes, and returns `lua_yield`.
5. An exception, or an argument error, becomes `luaL_error` carrying the function's name. The suspension request is cleared first, so it cannot leak into the next call.

A member read, `s.Width`, goes through the class's `__index` closure. Its upvalues are the members table, the class name and an optional fallback. A method is returned as a closure; a property or field is stored as a bare callable, so `__index` reads its thunk from the userdata header and calls it in place.

A method call, `s:Resize(2)`, goes through `__namecall` instead, which saves the `__index` call and the closure call. `ClassNamecall` looks the method up in `ClassInfo::Methods`, keyed by the address of the interned name that `lua_namecallatom` reports, and runs its thunk in place on the stack as the script left it. The map holds bound callables, overload sets and plain C functions such as `IsA`. It is rebuilt the first time it is used after the model's generation moves on, which happens on every commit and rollback. Every context it has held stays anchored in a per-class table, so a method replaced while it runs is not collected under it. Anything not in the map is resolved through `__index`, the closure's one upvalue, and called with `lua_call`; such a call cannot yield.

## The class model

A registered class has, in the VM:

| Table | Reachable by | Holds |
| --- | --- | --- |
| Metatable | `getmetatable` (locked) | `__index`, `__newindex`, `__type`, `__metatable`, and the operators |
| Members | `__index` upvalue | Methods, property getters, field getters, `IsA` |
| Setters | `__newindex` upvalue | Property and field setters |
| Public table | `Studio.Sprite` | Factories, static methods, constants |

Each is pinned in the registry by an integer ref held in `ClassInfo`, which also stores the class id, the base id and offset, the alias list and the lifetime control. A class id is a dense `uint32` from a counter; `ClassIdForToken` maps a type token (`&TypeToken<T>`) to it.

An instance is a userdata holding an `Object`:

| Field | Meaning |
| --- | --- |
| `Magic` | Identifies luna's own userdata, so a foreign one is never misread |
| `ClassId` | The instance's class |
| `Tag` | `Owned`, `Shared` or `Borrowed` |
| `Pointer` | The object |
| `Destroy` | How to destroy an owned object |
| `Control` | The `LifetimeHandle` control block for a borrowed object |
| `Shared` | A `shared_ptr<void>` held in place, for a shared object |

Reading an instance checks `Magic`, the class and, for a borrowed one, `Control->Alive`. A derived instance passed where a base is expected goes through `Model::RebaseTo`, which adds each class's stored base offset along the chain.

Inheritance copies the base's members, setters and metamethods into the derived class's tables at commit, skipping names the derived class already has.

## Registration pipeline

`Commit(Runtime &, Batch &&)` is the only place the VM and the model change. It runs in four steps.

**1. Validate.** Pure functions over the staged batch. They check names, duplicates, enum aliases, each callable's classes, name-versus-type clashes, member-kind clashes and that no namespace path runs into a non-table global. Nothing has been touched.

**2. Mark.** `Model::Mark()` records the sizes of the symbol list, the class list and the lifetimes.

**3. Link, under a guard.** The batch is linked inside `RunGuarded`, a `lua_pcall` through a closure made at start-up (so even setting up the call cannot run out of memory). Class tables are unlocked first, and when `StateOptions::Sandbox` is set so are the globals and the tables directly in them, with safeenv off. Linking creates classes, installs members, operators and constants, links functions, constants and enums, and last runs `RegisterValue` factories. **Every write is logged**: before a table slot changes, `RememberSlot` records what was there; overload lists, symbol edits, base edges, aliases, namespaces and class lifetimes are logged by the model.

**4. Seal or roll back.** On success the log is dropped. On a failure, whether a Lua error or an ordinary one such as a factory that returns nothing, the log is replayed newest first: slots restored, symbols and overload lists truncated, classes this batch created removed. The memory limit is lifted for this and a full collection run afterwards. The class tables are then locked again, and a sandboxed state gets `luaL_sandbox` again, after a success and after a rollback alike.

A Lua error inside the guard comes back as `registration failed: ...`, so `Commit` never throws.

## Callables and overloads

`MakeCall` erases any callable into a `Target`: a `Push` function that makes a closure, a `Context` function that makes the bare callable, the `Thunk` that invokes it, an `Accept` thunk for overloads, the arity, the required count, `Needs`, the class tokens in the signature, and `Describe`, which writes the signature as Luau types when reflection asks.

Every context pushed into a state is linked onto the runtime's list of callables (`ListCallable`), through `Prev` and `Next` in its `CallableHeader`, and unlinks itself when it is collected. Call statistics walk that list: each header's `Thunk` becomes a counting thunk and the original moves to `Original`, and switching off puts it back. `CallableTrampoline`, `__index`, `__namecall` and overload sets all call through the header's `Thunk`, so they all see the swap; `__namecall`'s method map is rebuilt because the model's generation moves on.

Registering a name a second time builds an **overload set**: one closure whose upvalues are the candidates, which keep them alive, and whose `OverloadSet` also holds each candidate's context. `OverloadThunk` calls each candidate's `Accept` in order and invokes the first that passes, through the candidate's header; `OverloadDispatch` is the closure around it, and `__namecall` calls `OverloadThunk` directly. `Accept` is `AcceptValue`, the strict test that never converts or mutates the stack.

## The scheduler

`Runtime` holds a `std::vector<Task>`, in handle order: a task is appended with the next handle, and compaction keeps the order. A `Task` is a coroutine, its registry ref, a wake time, an optional wait key, and an optional `Resume` function that pushes values for a `Wake`.

- `NextDue` is a lower bound on every live task's wake time. `NoteDue` lowers it whenever a wake time is written, and `PumpDue`, the walk `Tick` and `Execute` share, recomputes it as it goes. A `Tick` or `Execute` pass with the clock below it skips the walk. Tasks still run in list order, as they always have.
- `WaitCounts` counts the live tasks parked on each wait key. `SetWaitKey` keeps it in step, `HasWaiters` reads it, and `Wake` stops once it has found that many.
- `Cancel` finds a handle by binary search over the list.

- `ResumeTask` saves `HasRunning`, `RunningIndex` and the budget counter, resumes, and restores them, so a nested `Spawn`, `Execute` or `Chunk::Call` leaves the outer task intact. It marks the task `Running` so a nested pump cannot resume it.
- It never holds a reference into the vector across a resume, because a script can start tasks and grow it.
- `PumpScope` counts active scheduler loops. `CompactTasks` reclaims finished entries in place, and only when that count is zero.
- `CompleteSuspension` turns a `Suspend` or `Wait` request into a wake time or a wait key on the task that owns the **yielding coroutine**. A coroutine the script made (`coroutine.wrap`) has no task yet, so `Adopt` pins it and adds one, and from then on the scheduler resumes it directly. Its first resumer simply sees it yield.
- `StartTask` is the one way a function becomes a task. It makes the coroutine under the guard, lets the caller push the function and arguments (the preparing lambda is called in place, through a function pointer, not copied into a `std::function`), and either runs it to its first yield (`Now`) or leaves it for a `Tick` (`Next`, `After`). `Delegate::Spawn` and `task.spawn` both use it.
- A task can ask for the elapsed time on resume (`SuspendMeasured`), or be resumed with values (`Wake`). A values function that returns `-1` makes `ResumeTask` resume with `lua_resumeerror`, so the parked call raises the value it pushed. `PostWake` queues a wake in the `Mailbox`, a shared object the runtime holds, under its mutex; `DrainInbox` applies it on the state's thread at the start of `Tick` and each `Execute` or `Await` pass. A promise holds the mailbox too, so settling it after the state is gone posts into a closed mailbox and nothing happens.
- A task with a `TaskRecord` (a `TaskHandle` is waiting on it) has its outcome written there by `PumpOnce` as it finishes, its return values read off the finished coroutine's stack. `ReleaseTask` marks a record still running as cancelled.
- A debugger that steps breaks out of the interpreter with `lua_break`; `ResumeTask` sees `LUA_BREAK` and resumes the task again at once. See [Debugging](debugging.md#stepping).

## Interrupts and budgets

`lua_Callbacks::interrupt` is installed lazily: at construction when a budget is set, otherwise on the first `RequestInterrupt`, `StartProfiler` or `Debugger::RequestPause`. The hook ignores collector steps, decrements the budget, checks the atomic stop flag, and raises the reason with `lua_error` after making room on the stack. The reason string is behind a mutex. With no stop pending, it takes a profiler sample when one is due and serves a debugger's pause request; each is a null check when unused. `DisarmInterruptIfIdle` takes the hook away when the profiler stops or a pause is served and nothing else needs it, then checks the stop flag again, so a `RequestInterrupt` racing it from another thread is never lost.

## Budgets

A `TaskBudget` becomes a shared `BudgetState` on each task it covers; `StartTaskWith` and `Adopt` hand the running task's to the tasks it makes when `Inherit` is set. `ResumeTask` makes the resumed task's budget `ActiveBudget`, and the interrupt hook, installed while `BudgetedTasks` is not zero, counts safepoints against it and compares the bytes charged to its Luau memory category (`lua_setmemcat` on the task's thread) with the limit.

## The debugger

A `DebugCore` exists only after `State::Debug()`. While it does, `CompileInto` compiles at debug level 2 and records each loaded chunk's function in a weak-keyed table, so `lua_breakpoint` can patch it when a breakpoint is set, then or later. `debugbreak` and `debugstep` are installed with it; they cost nothing until a patched instruction or a single-stepping thread calls them. A pause runs the host's handler synchronously inside the hook. Reading frames, locals and upvalues, and evaluating, run in a protected call on the paused thread, so a failure comes back as text.

## Delegates

A `Delegate` stores the *main thread* of the state and a registry ref, not the coroutine that captured the function. `Invoke` takes a thread from `AcquireCallThread`: the state's one spare thread when no other invoke holds it, otherwise a fresh thread anchored on the main stack. It pushes the function and arguments and calls with `lua_pcall`, and `ReleaseCallThread` empties the thread and frees the spare on every way out. It is why a delegate survives the end of the task that registered it.

## Guarded calls

`RunGuarded(Runtime &, work, failure)` runs `work` under `lua_pcall` on the main thread through a closure created in the `State` constructor. It is used for the link phase, the rollback, and for creating a task and compiling into it. A Luau error or a `MarshalError` comes back as text.

## Symbols

`Model` keeps `SymbolEntries`, indexed by qualified name, behind a mutex. `Snapshot()` builds an immutable vector that `ReflectionSnapshot` and `SymbolRange` share, and caches it until a symbol changes. `docs.cpp` renders that vector.

## What was left out on purpose

| Left out | Why |
| --- | --- |
| Content-hashed 256-bit type and symbol ids | A dense counter is enough; nothing persists an id |
| A parallel descriptor model | The codec is templates, so there is no second description of a type to keep in step |
| `Freeze` and generation-keyed caches | Luau's own tables are the lookup, and a `vector` indexes by slot |
| A module lifecycle beyond reload | `ReloadModule` and `UnloadModule` cover editing a running program; nothing tracks which module requires which |
| `std::future` returns | A blocking `get()` cannot be waited on without a thread; `FromFuture` makes that thread explicit and returns a `Promise` |
| `ReturnPack`, `ExecutionPolicy` | `ValuePack` and `StateOptions` cover them |
| Annotation macros | Everything is declared through builders |
| Structural type conversion | A type is a scalar, a string, a container, or a registered class |
| Fault-injection hooks in the library | Tests drive real failures |

---

[← Previous: Performance](performance.md) · [Documentation index](README.md) · [Next: Testing and contributing →](testing-and-contributing.md)
