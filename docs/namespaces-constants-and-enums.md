# Namespaces, constants and enums

A namespace is a Luau table that groups registrations, such as `Studio.Text.Trim`. This page covers namespaces, how builders decide what gets published together, constants, published instances, enums, and the optional stable type key.

```cpp
luna::NamespaceBuilder studio = registry.RegisterNamespace("Studio");
luna::NamespaceBuilder text = studio.RegisterNamespace("Text");   // Studio.Text

text.RegisterFunction("Trim", [](std::string_view s) { return std::string(s); });
text.RegisterConstant("Limit", 80);
studio.RegisterConstant("Version", "0.1.0");
studio.Commit();   // publishes Studio.Text.Trim, Studio.Text.Limit and Studio.Version
```

## Namespaces

`RegisterNamespace` takes a name or a dotted path (`"Studio.Text"`). Missing tables on the way are created at commit. A segment that already holds something other than a table is refused before anything is written:

```text
cannot register 'blocked.fn': 'blocked' is already bound to a value that is not a table
```

A namespace and its child namespaces share one pending batch, which any of them publishes with `Commit()`.

| Call | What it does |
| --- | --- |
| `RegisterFunction(name, callable)` | Stages a function |
| `RegisterConstant(name, value)` | Stages a constant |
| `RegisterNamespace(name)` | Returns a child namespace that shares this batch |
| `RegisterClass<T>(name[, key])` | Returns a `ClassBuilder<T>` |
| `RegisterEnum<E>(name[, key])` | Returns an `EnumBuilder<E>` |
| `RegisterValue(name, factory[, policy])` | Stages one published instance |
| `Commit()` | Checks and publishes the batch: everything registered on this namespace and its children, and every class or enum staged into it. Returns a `RegistrationResult`. |

`BindingRegistry` has the same calls except `RegisterConstant`. On the registry a function or value is published at once; put constants in a namespace. `registry.BeginBatch()` returns a namespace builder for the global scope, to stage several global registrations and publish them together.

## Who publishes what

Each builder's `Commit()` publishes what that builder holds and nothing else:

```cpp
studio.RegisterFunction("Open", [] {});
luna::ClassBuilder<Sprite> sprites = studio.RegisterClass<Sprite>("Sprite");
sprites.Factory("new", [] { return Sprite{}; });
sprites.Commit();   // publishes Studio.Sprite only
studio.Commit();    // publishes Studio.Open
```

To publish a class or enum together with its namespace, all or nothing, call its `Stage()` instead. That hands it to the namespace, and the namespace's `Commit()` publishes everything as one batch:

```cpp
studio.RegisterFunction("Open", [](Sprite &s) { /* ... */ });
luna::ClassBuilder<Sprite> sprites = studio.RegisterClass<Sprite>("Sprite");
sprites.Factory("new", [] { return Sprite{}; });
sprites.Stage();    // nothing published yet
studio.Commit();    // Open and Sprite arrive together
```

This is how a function and a class it takes register together, and how two classes that take each other as parameters register at all, since a function over a class that is not registered yet is refused unless the class is in the same batch. See [Classes and userdata](classes-and-userdata.md#registration-order).

`Stage()` on a class or enum made from the `BindingRegistry` has no namespace to go to, so it fails with a message saying to call `Commit()`. For global entries, use `registry.BeginBatch()`.

A commit is all or nothing. It is checked in full before anything is written, and a failure after writing began (a factory that throws, running out of memory) is rolled back. A refused commit leaves the state as it was.

## Constants

```cpp
studio.RegisterConstant("Version", "0.1.0");
studio.RegisterConstant("Pi", 3.14159);
studio.RegisterConstant("Origin",
                        luna::OwnedValue::Table().SetField("x", 0).SetField("y", 0));
```

A constant is any `OwnedValue`: a number, a boolean, a string, or a table built at registration. It is written once, at commit. Classes have constants too; see [Classes and userdata](classes-and-userdata.md).

## Published values

`RegisterValue` publishes one instance of a registered class under a name, so a script reaches `Studio.Camera` without calling anything.

```cpp
static Camera camera;
luna::LifetimeHandle lifetime;

studio.RegisterValue("Camera", [] { return &camera; },
                     luna::OwnershipPolicy::Borrowed(lifetime));
```

The factory runs once, at commit, and what it returns is published.

| `OwnershipPolicy` | The factory returns | Meaning |
| --- | --- | --- |
| `LuaOwned()`, the default | `T` by value | The script owns the object |
| `Borrowed(handle)` | `T *` | The host owns it. It stops working when `handle.Invalidate()` is called. |
| `Shared()` | `std::shared_ptr<T>` | Shared between host and script |

A factory that returns nothing (a null pointer, an empty `OwnedValue`) fails the commit with `produced no value`, and the whole batch is rolled back.

## Enums

```cpp
enum class Channel : int { Debug = 10, Info = 20, Warning = 30 };

luna::EnumBuilder<Channel> channels = studio.RegisterEnum<Channel>("Channel");
channels.Value("Debug", Channel::Debug)
    .Value("Info", Channel::Info)
    .Value("Warning", Channel::Warning)
    .Alias("Default", "Info");
channels.Commit();
```

```lua
print(Studio.Channel.Info, Studio.Channel.Default)   --> 20   20
```

| Call | What it does |
| --- | --- |
| `Value(name, enumerator)` | Adds an enumerator |
| `Alias(alias, existing)` | Adds a second name for an existing enumerator or alias |
| `AsObjects()` | Publishes each enumerator as an object instead of a number |
| `Commit()` | Publishes the enum |
| `Stage()` | Hands it to its namespace's batch |

An enumerator is a plain number by default. An alias must name something that exists, or the commit fails with `aliases 'X', which is not one of its values`. An enum with no values is refused.

### Enumerator objects

With `AsObjects()`, each enumerator is one object, made once:

```lua
local info = Studio.Channel.Info
print(info.Name, info.Value, info.EnumName)   --> Info   20   Studio.Channel
print(info == Studio.Channel.Info)             --> true
print(typeof(info), tostring(info))            --> EnumItem   Studio.Channel.Info
```

Because each enumerator exists once, `==` compares them correctly.

### Enum parameters and returns

A C++ enum parameter reads a number, and a C++ enum return writes one. luna does not check that the number is one of the registered enumerators.

### Read-only

Enum tables and enumerators are read-only to scripts. `Studio.Channel.Info = 5` and `Studio.Channel.Info.Value = 9` are both errors, and `getmetatable` on an enumerator returns a lock message.

## Stable type keys

`RegisterClass` and `RegisterEnum` take an optional `luna::StableTypeKey`, a string that names the type independently of its C++ name and address:

```cpp
studio.RegisterClass<Sprite>("Sprite", luna::StableTypeKey("app.Sprite"));
```

It is stored with the class for tools that need an identity that survives a rename or a rebuild. Without one it defaults to the registered name.

---

[← Previous: Values and conversion](values-and-conversion.md) · [Documentation index](README.md) · [Next: Classes and userdata →](classes-and-userdata.md)
