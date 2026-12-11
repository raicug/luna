# luna

luna is a small C++20 library for embedding [Luau](https://luau.org). You register C++ functions, namespaces, enums and classes with builders, and scripts call them. Scripts run as coroutines on a scheduler, so a script can wait without blocking a thread and many scripts can share one.

**[Read the documentation](docs/README.md)**
[Setup](docs/setup.md) · [Getting started](docs/getting-started.md) · [Registering functions](docs/registering-functions.md) · [Classes](docs/classes-and-userdata.md) · [Tasks](docs/tasks-and-scheduling.md) · [Architecture](docs/architecture.md)

## What it does

You include `<luna/luna.hpp>` and link `luna::luna`. Your code never names a Luau type.

Registration goes through builders that stage what you describe. `Commit()` checks the whole batch before writing anything, and rolls back if something fails while writing, so a refused commit publishes nothing. It returns a result and never throws.

Functions can take and return numbers, strings, booleans, standard containers nested to any depth, registered classes by value, reference, pointer or `shared_ptr`, and values whose shape is decided at runtime. Optional trailing parameters, variadic functions and overload sets work. An exception in a function becomes a Luau error a script can catch.

Classes get factories, methods, properties with write hooks, fields, operators including generic `for`, constants and single inheritance. Instances can be owned by the script, shared, or borrowed from the host, with lifetime handles that revoke a borrowed object for every script at once.

A script that calls a waiting function, such as `task.wait`, yields its coroutine. The host advances a virtual clock with `Tick`, and a native function can return a `Promise` that another thread settles. Signals let scripts connect to host events or wait for the next one. Modules load through `require`, with relative names, aliases and hot reloading.

To keep scripts in check there are interrupts from any thread, instruction and memory limits for the whole state or for one script, sandboxing, and bindings scripts cannot rewrite. A `StatePool` lends out ready states and resets them between uses.

For tooling, luna generates typed `.d.luau` definitions, reports memory, task and call statistics, samples scripts with a profiler, and has a debugger with breakpoints and stepping. Values serialize to a binary form or JSON. The opt-in tools cost nothing while they are off.

An interactive ImGui demo is included as a separate target that uses the library the way any host does.

![luna demo](docs/images/demo.png)

## Build

Needs a C++20 compiler and CMake 3.20 or newer. CI builds and tests MSVC on Windows and GCC and Clang on Linux, including AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer builds. macOS Clang checks are also configured in CI. Luau is fetched during configure; set `LUNA_LUAU_SOURCE` to use a local tree instead.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
.\build\LunaBench.exe
```

| Target | Purpose |
| --- | --- |
| `luna`, alias `luna::luna` | The static library |
| `luna_tests` | Behaviour tests |
| `luna_hardening` | Conversion, serialization and scheduler regression tests |
| `luna_fuzz` (optional) | Malformed-input and conversion fuzzing |
| `luna_boundary` | Compiles every public header on its own |
| `LunaApp` | The smallest example program |
| `LunaBench` | Benchmarks with limits |
| `LunaDemo`, `LunaDemoSelfTest` | The ImGui demo and its self-test |

To add luna to your own project with FetchContent or `add_subdirectory`, and for every build option, see [Setup](docs/setup.md).

## Example

```cpp
#include <luna/luna.hpp>

#include <string>

struct Sprite {
  std::string Name;
  bool Visible = true;
  double Transparency = 0.0;
};

// Lets Sprite be used as a parameter or return type.
template <> struct luna::RegisteredClassTrait<Sprite> : std::true_type {};

int main() {
  luna::State state;
  luna::BindingRegistry registry = state.Bindings();

  luna::ClassBuilder<Sprite> sprites = registry.RegisterClass<Sprite>("Sprite");
  sprites.Factory("new", [](std::string name) { return Sprite{name}; })
      .Field("Name", &Sprite::Name)
      .Property("Visible", [](const Sprite &s) { return s.Visible; },
                [](Sprite &s, bool v) { s.Visible = v; })
      .Property("Transparency", [](const Sprite &s) { return s.Transparency; },
                [](Sprite &s, double v) { s.Transparency = v; },
                luna::PropertyPolicy::Notify(
                    [](Sprite &s, std::string_view name) { /* redraw */ }))
      .Method("Hide", [](Sprite &s) { s.Visible = false; });
  sprites.Commit();

  luna::RegisterTaskLibrary(registry);

  const luna::ExecutionResult result = state.Execute(R"(
    local s = Sprite.new("Square")
    s:Hide()
    task.wait(0.5)
    assert(s.Visible == false)
  )", "main.luau");
  return result ? 0 : 1;
}
```

`task.wait` suspends the script. `Execute` moves the scheduler's clock forward itself, so the script finishes; a host with a frame loop uses `Spawn` and `Tick` instead.

A host event that scripts can connect to:

```cpp
luna::Signal<void(double)> changed;
changed.Attach(state);
luna::RegisterSignal(state.Bindings(), "Changed", luna::StableTypeKey("app.Changed"),
                     changed);

changed.Connect([](double value) { /* a host handler */ });
changed.Fire(1.5);
```

```lua
Changed:Connect(function(value) print("changed to", value) end)
local value = Changed:Wait()   -- parks until the next Fire
```

## Performance

`bench/bench.cpp`, Release, MSVC `/O2 /Ob2`, median of 5 runs. Most workloads run through luna and again as the Luau a script author would write by hand; the difference is what luna adds. A negative difference means the binding is faster.

| Workload | Compared with | luna | Luau | Difference |
| --- | --- | ---: | ---: | ---: |
| Property read, 100-member class | `__index` plus a table read | 54 ns | 49 ns | 5 ns |
| Method call | a Luau method on a metatable | 56 ns | 35 ns | 20 ns |
| `Vector3` add | a table with `__add` | 124 ns | 193 ns | −69 ns |
| `OwnedValue` table, 8 fields and 2 instances | a `build()` that calls `Sprite.new()` twice | 1,104 ns | 513 ns | 592 ns |
| `task.wait(0)`, yield and resume | nothing | 1,035 ns | | |
| Register 260 functions and 100 properties | nothing | 1.19 ms | | |
| `Delegate::Invoke`, host to script | nothing | 65 ns | | |
| `Signal::Fire`, 16 host handlers | nothing | 156 ns | | |
| `Tick` with nothing due, 10,000 tasks waiting | nothing | 4.5 ns | | |
| `task.spawn` of a function that returns at once | nothing | 323 ns | | |

All 26 benchmark limits are met. The full table, including what each opt-in tool costs on and off, is in [Performance](docs/performance.md).

## Design

The public headers contain no Luau type or stack call. `convert.hpp` is the one exception: it includes `lua.h`, because the conversion code is inline templates, and that is what keeps calls cheap. `tests/boundary.cpp` compiles each public header on its own to keep this true.

Class and member ids are dense `uint32` slots from a counter. Each type's conversion is an inline template rather than a runtime description. Registration checks everything it can before writing, and logs every write after that, so a failure it could not foresee is rolled back rather than left half published.

## Not provided

`Freeze`, `Constructor` and `Singleton` (a `Factory` covers both), `ReturnPack`, `ExecutionPolicy`, annotation macros, and structural type conversion. [Architecture](docs/architecture.md#what-was-left-out-on-purpose) explains why.
