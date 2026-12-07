# Classes and userdata

`RegisterClass<T>` exposes a C++ class to scripts as typed userdata, with methods, properties, fields, operators and static functions. This page covers how a class is described, the operators, the order classes must be registered in, who owns an instance, inheritance, and what scripts cannot change.

```cpp
luna::ClassBuilder<Sprite> sprites = studio.RegisterClass<Sprite>("Sprite");

sprites.Factory("new", [](double w, double h) { return Sprite{w, h}; })
    .StaticMethod("Unit", [] { return Sprite{1, 1}; })
    .Method("Area", &Sprite::Area)
    .Property("Width", [](const Sprite &s) { return s.Width; },
              [](Sprite &s, double v) { s.Width = v; })
    .Property("Height", [](const Sprite &s) { return s.Height; })
    .Field("Name", &Sprite::Name)
    .Operator(luna::ClassOperator::ToText, &Sprite::ToText)
    .Constant("Max", 4096);
const luna::RegistrationResult result = sprites.Commit();
```

```lua
local s = Studio.Sprite.new(3, 4)
s.Width = 7
print(s:Area(), s.Height, tostring(s), Studio.Sprite.Max)
```

## Making a type bindable

A class has to opt in, with one line at global scope before it is used:

```cpp
template <> struct luna::RegisteredClassTrait<Sprite> : std::true_type {};
```

This is what lets a parameter or return of type `Sprite`, `Sprite &`, `Sprite *` or `std::shared_ptr<Sprite>` compile. Without it, such a signature stops the build with a `static_assert`. The older spelling `luna::detail::RegisteredClassTrait` works too.

## The class builder

| Call | What it does |
| --- | --- |
| `Factory(name, callable)` | A function on the class table that returns an instance, such as `Sprite.new(...)` |
| `StaticMethod(name, callable)` | A function on the class table with no receiver |
| `Method(name, callable)` | A function called with `:`. Its first parameter is the receiver, which the script does not count as an argument. A member function pointer works. |
| `Property(name, getter)` | A read-only property |
| `Property(name, getter, setter)` | A read-write property |
| `Property(name, getter, setter, PropertyPolicy::Notify(hook))` | A read-write property with a hook run after each successful write |
| `Field(name, &T::member)` | Read-write access to a data member, by value |
| `Field(name, &T::member, PropertyPolicy::Notify(hook))` | The same, with a write hook |
| `ReadOnlyField(name, &T::member)` | Read-only access to a data member |
| `Operator(op, callable)` | A metamethod; see [Operators](#operators) |
| `Constant(name, value)` | A value on the class table |
| `TypeName(name)` | What `typeof` reports, when it should not be the class name |
| `BaseOf<B>(baseName)` | Inherits from a registered base class |
| `BorrowedFrom(handle)` | Ties borrowed instances to a `LifetimeHandle`; see [Ownership](#ownership) |
| `Interned()` | One instance per native object; see [Object handles](object-handles.md#interned-classes) |
| `Commit()` | Publishes this class, and nothing else staged on its namespace |
| `Stage()` | Hands this class to its namespace, to be published with the rest of the batch |

Everything is checked before anything is written. Methods may share a name, which makes an overload set. A property or field may not share a name with a method or with another property or field, and a static function may not share one with a constant. Breaking these rules fails the commit with a message naming the member.

### Write hooks

```cpp
sprites.Property("Width", getter, setter,
                 luna::PropertyPolicy::Notify(
                     [](Sprite &self, std::string_view name) { redraw(self); }));

sprites.Field("Visible", &Sprite::Visible,
              luna::PropertyPolicy::Notify(
                  [](Sprite &self, std::string_view) { redraw(self); }))
    .ReadOnlyField("Id", &Sprite::Id);   // s.Id = 2 is an error
```

The hook runs after the setter succeeds, with the object and the property's name. If the setter throws, the hook does not run.

## Operators

| `ClassOperator` | Metamethod | Callable shape |
| --- | --- | --- |
| `Add`, `Subtract`, `Multiply`, `Divide`, `Modulo`, `Power` | `__add` to `__pow` | `(const T &, const T &) -> R` |
| `UnaryMinus` | `__unm` | `(const T &) -> R` |
| `Equal`, `Less`, `LessOrEqual` | `__eq`, `__lt`, `__le` | `(const T &, const T &) -> bool` |
| `Concatenate` | `__concat` | `(const T &, ...) -> R` |
| `Length` | `__len` | `(const T &) -> number` |
| `ToText` | `__tostring` | `(const T &) -> std::string` |
| `Call` | `__call` | `(const T &, ...) -> R` |
| `Iterate` | `__iter` | `(const T &, int control) -> value`; returning nothing ends the loop |
| `Index` | `__index` fallback | `(const T &, key) -> value`, for keys that are not members |
| `NewIndex` | `__newindex` fallback | `(T &, key, value)`, for keys that are not members |

`Index` and `NewIndex` only answer keys that are not members. A declared property always wins.

### Iteration

`Iterate` makes an instance usable in a generic `for`. The step function gets a control index counting from zero, and returns the next value, or nothing to stop:

```cpp
bags.Operator(luna::ClassOperator::Iterate,
              [](const Bag &self, int control) -> std::optional<double> {
                if (control >= self.Count())
                  return std::nullopt;
                return self.At(control);
              });
```

```lua
for index, value in bag do print(index, value) end   -- 1 a, 2 b, ...
```

The loop's first variable counts from 1.

## Registration order

A function whose signature mentions a class has to be registered after that class, or in the same commit:

```cpp
registry.Register("early", [](Sprite &s) { return s.Width; });
// refused: 'early' takes a class that is not registered; register the class
// first, or in the same commit
```

To put them in the same commit, stage the class into the namespace (or `registry.BeginBatch()`) that holds the function:

```cpp
luna::NamespaceBuilder batch = registry.BeginBatch();
batch.RegisterFunction("early", [](Sprite &s) { return s.Width; });
luna::ClassBuilder<Sprite> sprites = batch.RegisterClass<Sprite>("Sprite");
sprites.Factory("new", [] { return Sprite{}; }).Stage();
batch.Commit();
```

The rule exists because each class-typed parameter is resolved to its class when the function is linked. A class that is not there yet would leave the parameter accepting any instance, so luna refuses the registration instead. Classes inside containers count: `std::vector<Sprite>` needs `Sprite` too.

## Ownership

How an instance entered the script decides who owns its object:

| Model | Made by | Meaning |
| --- | --- | --- |
| Owned by the script | returning `T` by value, `Factory`, `OwnedValue::Instance<T>(value)` | The script owns a copy, destroyed with the userdata. A move-only type is moved in. |
| Shared | returning `std::shared_ptr<T>` | The script holds a reference to a shared object |
| Borrowed | returning `T *` or `T &`, `RegisterValue` with `Borrowed(handle)` | The script holds a pointer to an object the host owns |

A borrowed pointer is the risky one: the host can destroy the object while a script still holds it. Tie the class to a handle:

```cpp
luna::LifetimeHandle lifetime;
sprites.BorrowedFrom(lifetime);
sprites.Factory("pick", []() -> Sprite * { return &globalSprite; });
// ...
lifetime.Invalidate();   // before globalSprite is destroyed
```

After `Invalidate()`, a script that kept the instance gets `the instance is no longer available` on any read, write or call. Without `BorrowedFrom`, a borrowed instance is never invalidated, so use a handle whenever the object can die before the state. `RegisterValue(..., Borrowed(handle))` ties one published instance to a handle instead of the whole class.

`BorrowedFrom` covers a whole class with one handle. To revoke one object at a time, return a [`Handle<T>`](object-handles.md).

A `T &` return is borrowed too, so writes through it reach the host's object.

## Inheritance

```cpp
struct Entity { double Id = 0; double Describe() const; };
struct Player : Entity { double Score = 0; };

luna::ClassBuilder<Entity> entities = studio.RegisterClass<Entity>("Entity");
entities.Method("Describe", &Entity::Describe).Field("Id", &Entity::Id);
entities.Commit();

luna::ClassBuilder<Player> players = studio.RegisterClass<Player>("Player");
players.Factory("new", [] { return Player{}; }).Field("Score", &Player::Score);
players.BaseOf<Entity>("Studio.Entity");
players.Commit();
```

- The base has to be registered already, and is named by its registered name (`"Studio.Entity"`). A base later in the same commit is refused, and so is one whose C++ type is not `B`.
- The derived class gets the base's methods, properties, fields and operators. Its own definitions win. `__index`, `__newindex` and `__type` are not copied.
- A derived instance can be passed where the base is expected. luna adjusts the pointer by the base's offset, so a base that is not first (multiple inheritance) works.
- Every instance answers `obj:IsA("Name")`, which walks the base chain. Both the short name and the registered name match.
- Members added to a base after the derived class was committed do not reach the derived class.

## Registering a class again

Registering the same name for the same C++ type again extends the class: new members are added, and existing ones are kept. Registering a different type under a name that is taken fails with `already registered for a different type`. Registering the same type under a second name makes that name an alias, and `IsA` answers to both.

## What scripts cannot change

Scripts cannot rewrite what the host registered:

- `getmetatable(instance)` returns the string `The metatable is locked`, never the table;
- the class table (`Studio.Sprite`) and the tables behind it are read-only, so `Studio.Sprite.new = nil` is an error;
- enum tables and enumerators are read-only.

The host can still extend a class in a later commit. luna lifts the lock while it writes and puts it back after.

## Missing members

Reading a member the class does not have gives `nil`. With `StateOptions::StrictMembers` it raises `Wdith is not a valid member of Sprite`, so a misspelt name fails where it is written. Writing to anything that is not a writable member is always an error.

---

[← Previous: Namespaces, constants and enums](namespaces-constants-and-enums.md) · [Documentation index](README.md) · [Next: Object handles →](object-handles.md)
