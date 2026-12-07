# luna documentation

luna is a C++20 library for embedding [Luau](https://luau.org) in a program. You describe C++ functions, namespaces, enums and classes with builders, and scripts call them. Scripts run as coroutines on a scheduler, so they can wait without blocking a thread, and many can run on one thread.

```cpp
#include <luna/luna.hpp>

int main() {
  luna::State state;
  state.Bindings().Register("Add", [](double a, double b) { return a + b; });
  return state.Execute("assert(Add(20, 22) == 42)") ? 0 : 1;
}
```

The pages below start with the public API and work toward the internals. Each one opens with what it covers and an example, then gives the reference.

## Reading order

| # | Page | Covers |
| ---: | --- | --- |
| | **Getting going** | |
| 1 | [Setup](setup.md) | Adding luna to a CMake project, build options, installing |
| 2 | [Getting started](getting-started.md) | Building the repository and two first programs |
| | **Binding C++** | |
| 3 | [State and lifetime](state-and-lifetime.md) | `State`, its options and calls, moving, destroying, threads, sandboxing |
| 4 | [Registering functions](registering-functions.md) | Callables, parameters, returns, optional and variadic parameters, overloads |
| 5 | [Values and conversion](values-and-conversion.md) | The conversion table, `Value`, `OwnedValue`, `ValuePack`, custom codecs |
| 6 | [Namespaces, constants and enums](namespaces-constants-and-enums.md) | Namespaces, batches, constants, published values, enums |
| 7 | [Classes and userdata](classes-and-userdata.md) | Members, operators, ownership, inheritance, locking |
| 8 | [Object handles](object-handles.md) | `Handle<T>`, revoking one object, interned classes |
| | **Running scripts** | |
| 9 | [Tasks and scheduling](tasks-and-scheduling.md) | `Execute`, `Spawn`, `Tick`, waiting, the task library, chunks |
| 10 | [Async tasks and promises](async.md) | `Promise`, `Async`, `FromFuture`, `TaskHandle`, `Await` |
| 11 | [Signals and delegates](signals-and-delegates.md) | `Delegate`, `Signal`, `ScriptSignal` |
| 12 | [Reading and calling from the host](reading-and-calling-from-the-host.md) | `Get`, `Set`, `Call`, `Outcome` |
| 13 | [Modules](modules.md) | `require`, loaders, `DirectoryLoader` |
| 14 | [Module resolvers](module-resolvers.md) | Module keys, relative names, aliases, `DirectoryResolver` |
| 15 | [Hot reloading](hot-reloading.md) | `ReloadModule`, what code holding a module sees, `ModuleWatcher` |
| 16 | [State pooling](state-pooling.md) | `StatePool`, `Reset`, `IsolateGlobals` |
| | **Limits and errors** | |
| 17 | [Safety and limits](safety-and-limits.md) | Interrupts, the instruction budget, the memory limit, sandboxing |
| 18 | [Resource budgets](resource-budgets.md) | `TaskBudget`: instructions, memory and time for one script |
| 19 | [Errors and results](errors-and-results.md) | Result types, `ErrorDiagnostic`, every failure message |
| | **Tools** | |
| 20 | [Serialization](serialization.md) | The binary form, JSON, the `serialize` library |
| 21 | [Reflection and definitions](reflection-and-definitions.md) | Symbols, their types, `.d.luau` generation |
| 22 | [Statistics and profiling](statistics-and-profiling.md) | Memory and task counts, call counts and time, the sampling profiler |
| 23 | [Debugging](debugging.md) | Breakpoints, stepping, frames, locals, evaluation |
| | **Internals** | |
| 24 | [Performance](performance.md) | What a call costs, and the benchmark limits |
| 25 | [Architecture](architecture.md) | How a call and a commit work inside luna |
| 26 | [Testing and contributing](testing-and-contributing.md) | Running the checks, code style, making a change |

## Concepts

| Term | Meaning |
| --- | --- |
| State | One Luau VM with everything registered into it and its scheduler. A `luna::State`. Used from one thread at a time. |
| Binding | Something the host registered for scripts: a function, a class, an enum, a constant, a value. Made through a `BindingRegistry`, which `State::Bindings()` returns. |
| Commit | Publishing staged bindings. A commit is checked in full before anything is written and rolled back if it fails, so it publishes all or nothing. |
| Task | A script, or a function, running as a coroutine on the state's scheduler. A task can wait without blocking a thread. |
| Chunk | Compiled source that can be run many times. `State::Load` returns a `Chunk`. |
| Chunk name | The name source was loaded under, used in errors, tracebacks, the debugger and the profiler: `boot.luau:3: ...`. Unnamed source is `luna`. |
| Safepoint | A point where Luau lets the host step in: a loop back edge, a call or a return. Interrupts, budgets, the profiler and pause requests act there. |
| Clock | The scheduler's virtual time. It moves when the host calls `Tick`, or when `Execute` moves it forward. |
| Module key | The canonical name a module goes by once a resolver has worked it out from what the script wrote: `./button` asked from `ui/menu` is `ui/button`. |
| Lease | A state lent out by a `StatePool`, reset when it is given back. |

## What luna does

- Functions: free functions, function pointers, lambdas, functors and member function pointers, with optional trailing parameters, a variadic `ArgumentPack`, and overload sets chosen by a strict test that never changes the arguments.
- Values: numbers, booleans, strings, `std::optional`, `std::vector`, `std::map`, `std::unordered_map`, `std::pair` and `std::tuple`, nested to any depth, plus `OwnedValue` and `ValuePack` for shapes decided at runtime.
- Namespaces, constants and enums, including enums whose values are objects.
- Classes: factories, methods, static functions, properties with write hooks, fields, operators including generic `for`, constants, single inheritance with `IsA`, and owned, shared and borrowed instances. `Handle<T>` revokes one object at a time.
- A coroutine scheduler: `Suspend` from native code, `Spawn` and `Tick` from the host, `task.spawn`, `defer`, `delay`, `cancel` and `wait` for scripts, and wakes posted from other threads.
- Promises that a native function returns and a script waits on, settled from any thread, and task handles for the host to wait on scripts.
- Signals and delegates, typed from the host or made by scripts.
- Modules with `require`, file loaders, resolvers for relative names and aliases, and hot reloading.
- Limits: interrupts from any thread, a per-resume instruction budget, a memory ceiling, sandboxing, and per-script budgets of instructions, memory and time.
- Pools of ready states that are reset between uses.
- Serialization to a binary form and to JSON.
- Reflection, typed `.d.luau` definitions, runtime statistics, call counts, a sampling profiler and a debugger.
- All or nothing registration: a refused commit publishes nothing.

## Limits

- Nothing a program includes names a Luau type, except `lua_State *` in custom codecs. `convert.hpp` includes `lua.h` for the inline codecs, and `tests/boundary.cpp` checks that each public header compiles on its own.
- A `State` does no locking. Only the calls listed in [State and lifetime](state-and-lifetime.md#threads) are safe from another thread.
- Numbers are doubles. An integer above 2^53 loses precision, and a 64-bit integer parameter refuses a value out of its range.
- Not provided: documentation and attribute macros, `Freeze`, `Constructor` and `Singleton` (a `Factory` covers both), `ReturnPack`, `ExecutionPolicy`, and structural type conversion. See [Architecture](architecture.md#what-was-left-out-on-purpose) for why.

## Where things are

| Path | Holds |
| --- | --- |
| `include/luna/` | The public headers. `luna.hpp` includes all of them. |
| `src/` | The implementation, which uses Luau directly. Not public API. |
| `app/src/main.cpp` | The smallest complete program |
| `demo/` | An interactive ImGui host, and its self-test |
| `bench/bench.cpp` | The benchmarks and their limits |
| `tests/` | `tests.cpp` (behaviour), `boundary.cpp` (header hygiene), `package/` (install check) |

---

[← Project README](../README.md) · [Next: Setup →](setup.md)
