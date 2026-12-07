# Performance

What a call through luna costs, how it is measured, and what makes it cheap.

## Method

`bench/bench.cpp` is built as `LunaBench`. Run it from a Release build, because the numbers only mean something with inlining intact:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\build\LunaBench.exe
```

Each workload runs twice in the same state: once through a binding, and once as the Luau a script author would write by hand for the same effect. The number that matters is the **marginal cost**, bound minus hand-written. A negative delta means the binding is faster.

Every figure is the median of 5 runs. Each workload has a **gate**, an absolute limit on the delta, and the program reports `N of M gates met`.

## Results

Measured with MSVC `/O2 /Ob2`.

| Workload | Hand-written | Bound | Pure Luau | Delta | Gate |
| --- | --- | ---: | ---: | ---: | ---: |
| Property read, 100-member class | `__index` plus a table read | 57 ns | 48 ns | **9 ns** | 45 ns |
| Method call, member function | a Luau method on a metatable | 61 ns | 37 ns | **24 ns** | 60 ns |
| `Vector3` add | a table with `__add` | 133 ns | 196 ns | **−63 ns** | 60 ns |
| `OwnedValue` table, 8 fields and 2 instances | a `build()` that calls `Sprite.new()` twice | 1,095 ns | 518 ns | **577 ns** | 1.2 µs |
| `task.wait(0)`, yield and resume | none | 1,000 ns | | **1,000 ns** | 5 µs |
| Register 260 functions and 100 properties | none | 1.10 ms | | **1.10 ms** | 25 ms |
| `Delegate::Invoke`, host to script | none | 66 ns | | **66 ns** | 2 µs |
| `Signal::Fire`, 16 host handlers | none | 160 ns | | **160 ns** | 5 µs |
| `Tick` with nothing due, 10,000 tasks waiting | none | 10 ns | | **10 ns** | 50 µs |
| `task.spawn` of a function that returns at once | none | 318 ns | | **318 ns** | 10 µs |
| 8 scripts on 1 thread | none | 1 thread | | | 1 + 8 |

### The opt-in tools

Each tool is measured twice. Used and then switched off, or attached and idle, it runs a hot path against a plain state, and the gate is on the difference: a tool that is off must cost nothing. On, it records what the tool costs while it runs.

| Workload | Compared with | Tool | Plain | Delta | Gate |
| --- | --- | ---: | ---: | ---: | ---: |
| Method call, call statistics used then off | the same call in a plain state | 59 ns | 57 ns | **2 ns** | 10 ns |
| Method call, counted and timed | the same call in a plain state | 115 ns | 56 ns | **59 ns** | 200 ns |
| Luau call loop, profiler used then stopped | the same loop in a plain state | 18 ns | 18 ns | **0 ns** | 3 ns |
| Luau call loop, profiler sampling | the same loop in a plain state | 31 ns | 18 ns | **13 ns** | 30 ns |
| Luau call loop, debugger attached, a breakpoint elsewhere | the same loop in a plain state | 17 ns | 18 ns | **0 ns** | 3 ns |
| `require` of a loaded module | the same cache lookup written in Luau | 70 ns | 74 ns | **−4 ns** | 60 ns |
| Promise: await, resolve and resume | none | 961 ns | | **961 ns** | 20 µs |
| `Definitions()`, 240 functions and 100 properties | none | 0.42 ms | | **0.42 ms** | 50 ms |

| Luau call loop, after a budgeted task ended | the same loop in a plain state | 19 ns | 20 ns | **−1 ns** | 3 ns |
| Luau call loop, in a task with a budget | the same loop in a plain state | 38 ns | 18 ns | **20 ns** | 30 ns |
| `require` of a loaded module, through a resolver | the same cache lookup written in Luau | 224 ns | 75 ns | **149 ns** | 300 ns |
| Return a `Handle`, one instance per object | return a borrowed pointer, a new instance each time | 73 ns | 63 ns | **11 ns** | 100 ns |
| `serialize.encode` + `decode`, 43-field table | none | 9.0 µs | | **9.0 µs** | 50 µs |
| Pooled lease, run, return | a new state with 100 bindings, run | 17 µs | 318 µs | **−302 µs** | 0 |
| Global read and write, isolated globals | the same in a plain state | 16 ns | 47 ns | **−31 ns** | 20 ns |

The call loop is a Luau function called two million times, three safepoints per iteration, so it is what the interrupt hook would slow down. The existing workloads above are unchanged by the tools: none of them adds work to a call, a yield or a tick.

With `-DLUNA_ENABLE_LTO=ON`, which lets the compiler inline across luna and Luau, a property read takes 44 ns (6 ns faster than the hand-written Luau), a method call 43 ns (7 ns over it), a `Vector3` add 116 ns, `Delegate::Invoke` 53 ns and `task.spawn` 300 ns. The rest do not change measurably.

The `task.wait(0)` workload calls a chunk that waits and is never resumed, so it measures making a task while 50,000 others are still parked, garbage collector work included.

A bound property read is a metamethod call, so it is compared against a Luau metamethod, not against a plain table field. The plain-field comparison would measure the wrong thing.

## Why a call is cheap

- **No type erasure in the codec.** A parameter is read by an inline template specialisation, `ReadValue<A>`, compiled into the callable. There is no descriptor to look up and no string handling on the instance-read path.
- **Class ids are resolved once.** A callable stores the id of every class-typed parameter, resolved when it is linked, so the call path never looks a type up.
- **The callable is stored, not erased.** A `Callable` holds the lambda, function pointer or member-pointer wrapper itself, so there is no `std::function` between the dispatcher and the code.
- **A method call is one metamethod.** `obj:Method()` goes through `__namecall`, which finds the bound method by the address of its interned name and runs it in place, instead of an `__index` call that returns a closure and then a call to that closure.
- **An instance is made with its metatable attached.** A class whose id fits a Luau userdata tag (the first 127) has its instances made with `lua_newuserdatataggedwithmetatable`, so there is no registry read or `setmetatable` per instance.
- **A property read dispatches directly.** The getter is kept in the members table as a bare callable, not a closure, and `__index` invokes its thunk in place after one type check and one pointer read.
- **Dense identity.** A class id is a `uint32` slot from a counter. There are no hashes to compute.
- **A yield is a coroutine switch.** `Suspend` records the request, the call yields, and the scheduler resumes the coroutine. There is no thread, no sleep and no polling.
- **Errors stay off the hot path.** Formatting an argument error and raising it live in out-of-line functions, so a call that works carries none of that code.
- **An idle tick is free.** The scheduler keeps a lower bound on the next wake time, lowered by every write to a task's wake time and recomputed by each full walk, so a `Tick` before it returns at once instead of walking every waiting task. `Cancel` finds a task by binary search, since tasks are kept in handle order, and `HasWaiters` and `Wake` use a count per wait key.
- **A host call reuses its thread.** `Delegate::Invoke` runs on one spare thread kept for the life of the state; only an invoke made while another is running makes a new one.
- **A fire calls handlers in place.** Signals keep their handlers in a deque and only mark a handler disconnected during a fire, so the fire walks the live list instead of copying it.
- **Safepoints cost nothing until asked.** The interrupt hook is not installed until a budget, a `RequestInterrupt`, the profiler or a debugger's pause request needs it, and the profiler and the debugger take it away when they are done.
- **Tools that are off are not on the path.** Call statistics swap a callable's thunk for a counting one and put it back when switched off, so an uncounted call runs exactly as before. A debugger's breakpoint patches one instruction of the chunks it names; a profiler or debugger that is off is a null pointer the scheduler and the interrupt hook check.

## Where time goes

| Cost | Why |
| --- | --- |
| Building a table result | Mostly on the host: building the `OwnedValue` takes about 500 ns of the 600 ns, because each value is large (the userdata alternative holds two strings) and each field is moved into a vector. Pushing it is a raw table write per field and one userdata allocation per instance |
| An overloaded call | The candidate checks run first, and then the winner reads its arguments again |
| Making a task | A new coroutine, pinned in the registry, for every task. Coroutines are not reused, because a script can keep `coroutine.running()` and would then see another task under it |
| A thrown exception | Caught at the boundary and rethrown as a Luau error; keep it for real errors |
| A traceback | Computed once for an error that reaches the host, never for one a script catches |

## Registration cost

Registering is a one-time cost. 360 registrations take about 0.8 ms, dominated by creating the closures and recording what to undo if the commit fails. A batch is validated in one pass over its staged data, with the symbol list indexed by name, so a large API does not slow each registration down.

## Reproducing

`LunaBench` prints `pass` or `FAIL` beside each of its 26 gates and a summary line, `N of M gates met`. It exits 0 either way, so a CI step has to read the summary. The gates are generous on purpose: they catch a regression of an order of magnitude, not 5%.

---

[← Previous: Debugging](debugging.md) · [Documentation index](README.md) · [Next: Architecture →](architecture.md)
