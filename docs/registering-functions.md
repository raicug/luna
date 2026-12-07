# Registering functions

A registered function is a C++ callable that scripts can call by name. This page covers what can be registered, what parameters and return types luna converts, optional and variadic parameters, overloads, errors, and functions that wait.

```cpp
luna::BindingRegistry registry = state.Bindings();

registry.Register("Add", [](double a, double b) { return a + b; });
registry.RegisterFunction("Greet", [](std::string name) { return "hello " + name; });
registry.Register("Tools.Text.Trim", [](std::string_view s) { return std::string(s); });
```

`Register` and `RegisterFunction` are the same call. Both return a `RegistrationResult` and never throw. A dotted name creates the namespaces on the way, so the last one is reached as `Tools.Text.Trim(...)`. To register several things at once, or to group them, use a namespace builder; see [Namespaces, constants and enums](namespaces-constants-and-enums.md).

## The registry

| Call | What it does |
| --- | --- |
| `Register(name, callable)`, `RegisterFunction(name, callable)` | Publishes one function |
| `RegisterNamespace(path)` | Returns a builder for a namespace |
| `RegisterClass<T>(name[, key])` | Returns a builder for a class |
| `RegisterEnum<E>(name[, key])` | Returns a builder for an enum |
| `RegisterValue(name, factory[, policy])` | Publishes one instance; see [Published values](namespaces-constants-and-enums.md#published-values) |
| `BeginBatch()` | Returns a builder for the global scope, whose `Commit()` publishes everything staged on it together |
| `Reflection()` | A snapshot of what is registered |
| `Owner()` | The `State`, or `nullptr` once it is gone |

A `BindingRegistry` is a small handle. Copy it freely; it follows its state through a move.

## What can be registered

| Form | Example |
| --- | --- |
| A free function or function pointer | `&Add` |
| A lambda, captures included | `[&world](double x) { ... }`. The lambda is copied into the VM. |
| A functor with one non-template `operator()` | A generic lambda (`auto` parameters) is refused at compile time |
| A member function pointer | Only on a class: `.Method("Area", &Sprite::Area)` |

A signature luna cannot read, or a parameter or return type it cannot convert, stops the build with a `static_assert` that says what to do: specialise `RegisteredClassTrait` for a class, or `CustomCodec` for a type of your own.

## Parameters

Each parameter is read from the script's argument in the same position. A wrong type fails the call with a message naming the function and the position:

```text
luna:1: argument 1 of Add: expected a number, got string
```

| C++ parameter | Accepts |
| --- | --- |
| `bool` | a boolean |
| `int`, `double`, `float`, any integer or enum type | a number. An integer type also refuses a fraction and a value out of its range. |
| `std::string`, `std::string_view` | a string. A number is converted when the function is not overloaded. |
| `std::optional<T>` | what `T` accepts, or `nil`, or nothing |
| `std::vector<T>`, `std::map<K, V>`, `std::unordered_map<K, V>`, `std::pair`, `std::tuple` | a table, read element by element |
| a registered class: `T`, `const T &`, `T &`, `T *`, `std::shared_ptr<T>` | an instance of that class or one derived from it |
| `luna::Handle<T>` | an instance made from a handle; see [Object handles](object-handles.md) |
| `luna::Delegate<R(A...)>` | a function, kept for later; see [Signals and delegates](signals-and-delegates.md) |
| `luna::ArgumentPack` | every argument from this position on |
| `luna::OwnedValue`, `luna::Value` | any value |

A `std::string_view` points into the script's string and is valid only during the call. Copy it to keep it.

### Optional parameters

A `std::optional<T>` parameter or an `ArgumentPack` can be left out. Once one parameter can be left out, every parameter after it must be able to be too; this is checked at compile time.

```cpp
registry.Register("Scale", [](double v, std::optional<double> by) {
  return v * by.value_or(2.0);
});
// Scale(3) == 6, Scale(3, 10) == 30
```

### Any number of arguments

An `ArgumentPack` collects the remaining arguments. It reads them only when asked, so a call pays for the arguments it looks at.

```cpp
registry.Register("print", [](luna::ArgumentPack args) {
  for (std::size_t i = 0; i < args.Size(); ++i) {
    const luna::Value v = args.View(i);   // a view, valid during the call
    if (v.IsNumber())
      std::printf("%g ", v.AsNumber());
    else if (v.IsString())
      std::printf("%.*s ", (int)v.AsString().size(), v.AsString().data());
  }
});
```

| `ArgumentPack` call | What it does |
| --- | --- |
| `Size()`, `Empty()` | How many arguments it holds |
| `View(i)` | A `Value`: a read-only view, valid during the call |
| `At(i)` | An `OwnedValue`: a copy the host keeps |
| `GetVM()` | The running VM, for `luna::StateFromVM` |

See [Values and conversion](values-and-conversion.md) for `Value` and `OwnedValue`.

## Return values

| C++ return | What the script gets |
| --- | --- |
| `void` | nothing |
| a number, `bool`, string | one value |
| an enum | its number |
| `std::vector<T>`, `std::map<K, V>` | a table |
| `std::optional<T>` | the value, or nothing at all when empty |
| `std::pair<A, B>` | two values |
| `std::tuple<A, B, C>` | three values |
| `OwnedValue` | one value, which may be a table |
| `ValuePack` | as many values as it holds |
| a registered class by value | a new instance the script owns. It is moved, so move-only types work. |
| `T &` | the host's own object, borrowed. Writes reach it. |
| `T *` | the host's object, borrowed. `nullptr` becomes `nil`. |
| `std::shared_ptr<T>` | a shared instance. An empty pointer becomes `nil`. |
| `luna::Handle<T>` | the object's one instance; see [Object handles](object-handles.md) |
| `luna::Promise<T>` | the script waits for the value; see [Async tasks and promises](async.md) |
| `luna::Chunk` | the compiled function; see [Tasks and scheduling](tasks-and-scheduling.md#handing-a-chunk-to-a-script) |

A pair or tuple inside a container becomes a table. Only one returned directly becomes several values.

A `T &` or `T *` return gives the script a pointer luna cannot keep alive. If the object can be destroyed while scripts run, tie it to a `LifetimeHandle` with `ClassBuilder::BorrowedFrom`, or return a `Handle<T>`. See [Classes and userdata](classes-and-userdata.md#ownership).

## Errors inside a function

An exception that escapes a registered function becomes a Luau error the script can catch with `pcall`. The message starts with the function's name:

```cpp
registry.Register("Parse", [](std::string text) { return std::stoi(text); });
// pcall(Parse, "x") -> false, "luna:1: Parse: invalid stoi argument"
```

luna catches the exception at the boundary because letting it unwind through Luau's frames would be undefined behaviour. Keep exceptions for real errors: catching and re-raising costs far more than a normal return.

## Overloads

Register the same name more than once and the registrations form an overload set. A call tries the candidates in the order they were registered and runs the first that accepts the arguments.

```cpp
registry.Register("Describe", [](std::string s) { return "text " + s; });
registry.Register("Describe", [](double n) { return std::string("number"); });
// Describe("a") runs the first, Describe(5) the second
```

The test is strict and never changes the arguments:

- a number does not pass for a string, nor a string for a number;
- an integer parameter refuses a fraction or a value out of range, so with `f(int)` then `f(double)`, `f(2.5)` goes to the second;
- the count has to fit: too few arguments, or too many for a candidate without an `ArgumentPack`, rule it out.

Because the test converts nothing, a candidate that is turned down cannot change what the next one sees. When none accepts, the call fails with `no overload of 'Describe' accepts 2 arguments`.

| Where | The same name twice in one commit | The same name in a later commit |
| --- | --- | --- |
| A global or namespace function | refused as a duplicate | added to the overload set |
| A class's methods, static methods and factories | overload set | overload set |

Reflection reports an overloaded name as `SymbolKind::OverloadSet`, and the generated definitions declare it as the intersection of its candidates.

## Functions that wait

A function can suspend the script that called it:

```cpp
registry.Register("wait", [](double seconds) { luna::Suspend(seconds); });
```

`luna::Suspend` takes effect when the function returns: the script yields, no thread is blocked, and the scheduler resumes it later. Only a script running as a task can wait. See [Tasks and scheduling](tasks-and-scheduling.md#suspending-from-native-code).

## Locked registrations

`state.LockConfiguration()` refuses every later commit with `the state's bindings are locked`. A [`StatePool`](state-pooling.md) locks its states once they are set up. `state.Sandbox()` also refuses commits; `StateOptions::Sandbox` does not.

---

[← Previous: State and lifetime](state-and-lifetime.md) · [Documentation index](README.md) · [Next: Values and conversion →](values-and-conversion.md)
