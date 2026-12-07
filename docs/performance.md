# Performance

This page covers what a call through luna costs, how it is measured, which limits the benchmark enforces, and why the common paths are cheap.

## How it is measured

`bench/bench.cpp` is built as `LunaBench`. Run it from a Release build, because the numbers only mean something with inlining on:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\build\LunaBench.exe
.\build\LunaBench.exe --json results.json
```

Most workloads run twice in the same kind of state: once through a binding, and once as the Luau a script author would write by hand for the same effect. The number that matters is the difference, bound minus hand-written. A negative difference means the binding is faster. Workloads with nothing to compare against report their own cost.

Every figure is the median of 5 runs. Each workload has a limit on its difference, and the program prints `pass` or `FAIL` beside each one and a summary line, `N of M gates met`. The limits are generous on purpose: they catch a regression of an order of magnitude, not 5%.

`LunaBench` exits with 1 when a limit is missed. CTest runs it as `luna_bench` in Release builds and writes `bench-results.json` into the build directory.

## Results

Measured with MSVC `/O2 /Ob2` on Windows.

| Workload | Compared with | Bound | Luau | Difference | Limit |
| --- | --- | ---: | ---: | ---: | ---: |
| Property read, 100-member class | `__index` plus a table read | 54 ns | 49 ns | 5 ns | 45 ns |
| Method call, member function | a Luau method on a metatable | 56 ns | 35 ns | 20 ns | 60 ns |
| `Vector3` add | a table with `__add` | 124 ns | 193 ns | −69 ns | 60 ns |
| `OwnedValue` table, 8 fields and 2 instances | a `build()` that calls `Sprite.new()` twice | 1,104 ns | 513 ns | 592 ns | 1.2 µs |
| `task.wait(0)`, yield and resume | nothing | 1,035 ns | | 1,035 ns | 5 µs |
| Register 260 functions and 100 properties | nothing | 1.19 ms | | 1.19 ms | 25 ms |
| `Delegate::Invoke`, host to script | nothing | 65 ns | | 65 ns | 2 µs |
| `Signal::Fire`, 16 host handlers | nothing | 156 ns | | 156 ns | 5 µs |
| `Tick` with nothing due, 10,000 tasks waiting | nothing | 4.5 ns | | 4.5 ns | 50 µs |
| `task.spawn` of a function that returns at once | nothing | 323 ns | | 323 ns | 10 µs |
| 8 scripts on 1 thread | nothing | 1 thread | | | 1 thread |

A bound property read is a metamethod call, so it is compared with a Luau metamethod, not with a plain table field.

The `task.wait(0)` workload calls a chunk that waits and is never resumed, so it measures making a task while 50,000 others are still parked, garbage collection included.

### The opt-in tools

Each opt-in tool is measured twice. Used and then switched off, or attached and idle, it runs a hot path against a plain state, and the limit is on the difference: a tool that is off must cost nothing. Switched on, it records what the tool costs while it runs.

| Workload | Compared with | Tool | Plain | Difference | Limit |
| --- | --- | ---: | ---: | ---: | ---: |
| Method call, call statistics used then off | the same call in a plain state | 55 ns | 55 ns | 0 ns | 10 ns |
| Method call, counted and timed | the same call in a plain state | 115 ns | 54 ns | 61 ns | 200 ns |
| Luau call loop, profiler used then stopped | the same loop in a plain state | 18 ns | 18 ns | 0 ns | 3 ns |
| Luau call loop, profiler sampling | the same loop in a plain state | 31 ns | 18 ns | 13 ns | 30 ns |
| Luau call loop, debugger attached, breakpoint elsewhere | the same loop in a plain state | 18 ns | 18 ns | 0 ns | 3 ns |
| Luau call loop, after a budgeted task ended | the same loop in a plain state | 18 ns | 18 ns | 0 ns | 3 ns |
| Luau call loop, in a task with a budget | the same loop in a plain state | 36 ns | 18 ns | 19 ns | 30 ns |
| `require` of a loaded module | the same cache lookup written in Luau | 72 ns | 78 ns | −6 ns | 60 ns |
| `require` of a loaded module, through a resolver | the same cache lookup written in Luau | 220 ns | 75 ns | 146 ns | 300 ns |
| Return a `Handle` | return a borrowed pointer | 72 ns | 60 ns | 12 ns | 100 ns |
| Global read and write, `IsolateGlobals` | the same in a plain state | 16 ns | 46 ns | −30 ns | 20 ns |
| Promise: wait, resolve and resume | nothing | 934 ns | | 934 ns | 20 µs |
| `serialize.encode` and `decode`, 43-field table | nothing | 8.8 µs | | 8.8 µs | 50 µs |
| Pooled lease, run, return | a new state with 100 bindings, run | 13 µs | 304 µs | −291 µs | 0 |
| `Definitions()`, 240 functions and 100 properties | nothing | 0.40 ms | | 0.40 ms | 50 ms |

The call loop is a Luau function called two million times, three safepoints per iteration, so it is what an interrupt hook would slow down. None of the tools adds work to a call, a yield or a tick while it is off, which is why the first table does not change when they are compiled in.

### Link-time optimisation

With `-DLUNA_ENABLE_LTO=ON`, which lets the compiler inline across luna and Luau, a property read takes 44 ns (faster than the hand-written Luau), a method call 43 ns, a `Vector3` add 116 ns, `Delegate::Invoke` 53 ns and `task.spawn` 300 ns. The rest do not change measurably. See [Setup](setup.md#sanitizers-and-link-time-optimisation) for when to use it.

## Why a call is cheap

| Design | Effect |
| --- | --- |
| Parameters are read by inline templates (`ReadValue<A>`) compiled into each function | No descriptor lookup and no string handling when a call reads its arguments |
| Class ids are resolved when a function is linked | The call path never looks a type up |
| The callable is stored as itself, not in a `std::function` | The dispatcher calls the lambda or function pointer directly, and can inline it |
| A method call goes through `__namecall`, which finds the method by the address of its interned name | One metamethod instead of an `__index` call that returns a closure and then a call to it |
| Instances of the first 127 classes are made with their metatable attached, by Luau userdata tag | No registry read or `setmetatable` per instance |
| A property getter is kept as a bare callable | `__index` calls it in place after one type check and one pointer read |
| A class id is a dense `uint32` | No hashing |
| A wait is a coroutine yield | No thread, no sleep, no polling |
| Error formatting lives in functions that are never inlined | A call that works carries none of that code |
| The scheduler keeps a lower bound on the next wake time | A `Tick` with nothing due returns at once instead of walking every waiting task. `Cancel` finds a task by binary search, and `HasWaiters` and `Wake` use a count per wait key. |
| `Delegate::Invoke` reuses one spare thread | Only an invoke made while another is running makes a new one |
| Signals mark a disconnected handler instead of removing it mid-fire | `Fire` walks the live list without copying it |
| The interrupt hook is installed only when something needs it | Safepoints cost nothing until a budget, an interrupt, the profiler or the debugger asks |
| Opt-in tools that are off are a null pointer, or a swapped function pointer put back | Nothing on the call path |

## Where time goes

| Cost | Why |
| --- | --- |
| Building a table result | Mostly on the host: building the `OwnedValue` takes about 500 ns of the 600 ns, because each value is large and each field is moved into a vector. Pushing it is a raw table write per field and one allocation per instance. |
| An overloaded call | Each candidate's check runs first, and then the chosen one reads its arguments again |
| Making a task | A new coroutine, pinned in the registry, for every task. Coroutines are not reused, because a script can keep `coroutine.running()` and would then see another task under it. |
| A thrown exception | Caught at the boundary and raised again as a Luau error. Keep exceptions for real errors. |
| A traceback | Read once, for an error that reaches the host, never for one a script catches |

## Registration

Registering is a one-time cost. 360 registrations take about 1.2 ms, mostly making the closures and recording what to undo if the commit fails. A batch is checked in one pass over its staged data, with the symbol list indexed by name, so a large API does not slow each registration down. Luau types for definitions are worked out only when reflection is read.

---

[← Previous: Debugging](debugging.md) · [Documentation index](README.md) · [Next: Architecture →](architecture.md)
