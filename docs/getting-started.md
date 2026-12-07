# Getting started

This page builds the repository, runs its tests, and walks through two programs: one that registers a function, and one with a namespace, an enum, a class and a script that waits.

## Building and testing

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

CTest runs `luna_tests`, `luna_boundary` and `luna_demo` (the demo's self-test without a window). In a Release build it also runs `luna_bench`, which fails when a benchmark goes over its limit and writes `bench-results.json` into the build directory. To run the benchmarks yourself:

```powershell
.\build\LunaBench.exe
.\build\LunaBench.exe --json results.json
```

## A first program

```cpp
#include <luna/luna.hpp>

int main() {
  luna::State state;
  if (!state.IsReady())
    return 1;

  const luna::RegistrationResult registered = state.Bindings().Register(
      "Add", [](double a, double b) { return a + b; });
  if (!registered)
    return 1;

  const luna::ExecutionResult ran = state.Execute("assert(Add(20, 22) == 42)");
  return ran ? 0 : 1;
}
```

Link the program to `luna::luna`. A new state has Luau's standard libraries open: `assert`, `math`, `string`, `table`, `coroutine`, `bit32`, `buffer`, `utf8`, `os` and the rest.

What happens here:

1. `luna::State` makes a Luau VM. `IsReady()` is false only if it could not be made.
2. `Bindings()` returns the `BindingRegistry` every registration goes through. `Register` reads the lambda's signature, checks it, and publishes `Add` as a global function. It returns a result instead of throwing.
3. `Execute` compiles the source and runs it to the end. A failure comes back in the `ExecutionResult`, with the chunk name and line.

## A larger program

A namespace with a constant, an enum, a class with a property and a write hook, and a script that waits.

```cpp
#include <luna/luna.hpp>

#include <cstdio>
#include <string>

struct Sprite {
  double Width = 1.0;
  double Height = 1.0;
  int Writes = 0;

  double Area() const { return Width * Height; }
  std::string ToText() const {
    return "Sprite(" + std::to_string(Width) + "x" + std::to_string(Height) + ")";
  }
};

// Makes Sprite usable as a parameter or return type. One line, at global scope.
template <> struct luna::RegisteredClassTrait<Sprite> : std::true_type {};

enum class Channel : int { Debug = 10, Info = 20 };

int main() {
  luna::State state;
  luna::BindingRegistry registry = state.Bindings();

  luna::NamespaceBuilder studio = registry.RegisterNamespace("Studio");
  studio.RegisterConstant("Version", "0.1.0");

  luna::EnumBuilder<Channel> channels = studio.RegisterEnum<Channel>("Channel");
  channels.Value("Debug", Channel::Debug)
      .Value("Info", Channel::Info)
      .Alias("Default", "Info");
  channels.Commit();

  luna::ClassBuilder<Sprite> sprites = studio.RegisterClass<Sprite>("Sprite");
  sprites.Factory("new", [](double w, double h) { return Sprite{w, h}; })
      .Method("Area", &Sprite::Area)
      .Property("Width", [](const Sprite &s) { return s.Width; },
                [](Sprite &s, double v) { s.Width = v; },
                luna::PropertyPolicy::Notify(
                    [](Sprite &s, std::string_view) { ++s.Writes; }))
      .Operator(luna::ClassOperator::ToText, &Sprite::ToText);
  const luna::RegistrationResult committed = sprites.Commit();
  if (!committed) {
    std::printf("%s\n", committed.Message().c_str());
    return 1;
  }
  studio.Commit();   // the Version constant

  luna::RegisterTaskLibrary(registry);   // task.wait and friends
  registry.Register("print", [](luna::ArgumentPack args) {
    for (std::size_t i = 0; i < args.Size(); ++i)
      std::printf("%s ", args.At(i).ToText().value_or("?").c_str());
    std::printf("\n");
  });

  const luna::ExecutionResult result = state.Execute(R"(
    local s = Studio.Sprite.new(3, 4)
    s.Width = 7
    print(tostring(s), "area", s:Area(), "channel", Studio.Channel.Default)
    task.wait(0.5)
    print("half a second later")
  )", "main.luau");
  if (!result)
    std::printf("%s\n", result.Message().c_str());   // main.luau:4: ...
  return result ? 0 : 1;
}
```

What to take from it:

- Each builder publishes what it holds. The enum's `Commit()` and the class's `Commit()` publish only themselves; `studio.Commit()` publishes what was registered on the namespace itself. To publish them all as one batch, call `Stage()` on the enum and the class and commit the namespace. See [Namespaces, constants and enums](namespaces-constants-and-enums.md#who-publishes-what).
- `Commit()` never throws. A refused commit leaves the state untouched, and `Message()` says why.
- The second argument to `Execute` is the chunk name used in errors and tracebacks.
- `task.wait` suspends the script without blocking a thread. `Execute` moves the scheduler's clock forward itself, so the script still finishes. A host with a frame loop uses `Spawn` and `Tick` instead; see [Tasks and scheduling](tasks-and-scheduling.md).
- The `Notify` hook runs after each successful write to `Width`, with the object and the property name.

## More examples

`app/src/main.cpp` registers a function, a namespace, an enum, a class, a function that waits and one that returns a table, runs a script against them and checks the results. It is the quickest way to see most of the API in one file. `tests/tests.cpp` has a test for every behaviour these pages describe.

## Where next

[State and lifetime](state-and-lifetime.md) covers what a `State` owns and what happens when it moves or goes away. [Registering functions](registering-functions.md) covers what a function can take and return.

---

[← Previous: Setup](setup.md) · [Documentation index](README.md) · [Next: State and lifetime →](state-and-lifetime.md)
