# Reflection and definitions

Everything registered is recorded as a list of symbols, each with its kind and, where luna knows it, its Luau type. You can walk the list for an autocomplete palette, take a copy that outlives the state, or render it as a `.d.luau` definitions file so an editor can check scripts against your API. This page covers symbols, snapshots, symbol types, and the generated definitions.

```cpp
for (const luna::Symbol &entry : state.Symbols())
  std::printf("%-40s %d\n", entry.QualifiedName().c_str(), (int)entry.Kind());

std::ofstream("definitions.d.luau") << state.Definitions();
```

## Symbols

| Call | What it does |
| --- | --- |
| `Name()` | The last segment: `Area` |
| `QualifiedName()` | The full path: `Studio.Sprite.Area` |
| `Kind()` | A `SymbolKind` |
| `Arity()` | How many arguments the function takes, or -1 when unknown. A method's receiver is not counted. |
| `Required()` | How many of them cannot be left out, or -1 |
| `Type()` | Its Luau types as a `SymbolType`, or null; see [Types](#types) |

| `SymbolKind` | A |
| --- | --- |
| `Function` | Global or namespace function |
| `Method`, `StaticMethod`, `Factory` | Class function |
| `Property`, `Field` | Class data member |
| `Class` | Registered class |
| `Enumeration`, `Enumerator`, `EnumeratorAlias` | Enum, one of its values, an alias |
| `Constant` | Constant, class constant or published value |
| `Namespace` | Namespace table |
| `OverloadSet` | Name registered more than once |

A derived class lists its inherited members alongside its own, so a palette for `Player` shows what it got from `Entity`. `require` appears as a function once a loader is set.

## Snapshots

`state.Symbols()` is a view of the list as it is now. `state.Reflection()` returns a `ReflectionSnapshot`, a copy that owns its strings and never changes:

```cpp
luna::ReflectionSnapshot snapshot = state.Reflection();
// later, after more registration, even after the state is gone:
for (const luna::Symbol &entry : snapshot.Symbols()) { /* ... */ }
```

| Call | What it does |
| --- | --- |
| `IsValid()` | False for a default-made snapshot |
| `Size()` | How many symbols it holds |
| `Symbols()` | A `SymbolRange` to iterate |

A snapshot is safe to read from any thread. Taking one while another thread commits is safe too, because the symbol list is locked while it is read. `BindingRegistry::Reflection()` returns the same thing.

## Types

| `SymbolType` field | Meaning |
| --- | --- |
| `Parameters` | A function's parameter types, without a method's receiver. One that can be left out ends in `?`. |
| `Variadic` | The function takes any number of further arguments (an `ArgumentPack`) |
| `Returns` | `()` for nothing, a type, `(number, string)` for several values, or `...any` for a `ValuePack` |
| `Method` | Called with `:`. True for a method and for an overload set of methods. |
| `Value` | The type of a property, field, constant or enumerator |
| `ReadOnly` | A property with no setter |
| `Overloads` | Each candidate of an overload set, in registration order |
| `TypeName`, `Base` | A class's type name and its base's |

Every string is Luau type syntax. The types come from the C++ signatures:

| C++ | Luau |
| --- | --- |
| `bool` | `boolean` |
| a number or an enum | `number` |
| `std::string`, `std::string_view` | `string` |
| `std::optional<T>` | `T?`. As a trailing parameter it can be left out. |
| `std::vector<T>` | `{T}` |
| `std::map<K, V>`, `std::unordered_map<K, V>` | `{[K]: V}` |
| `std::pair`, `std::tuple` | `{any}` as a parameter, several values as a return |
| a registered class by value, reference or `shared_ptr` | its type name. A pointer or `shared_ptr` return can be `nil`, so `T?`. |
| `Handle<T>` | `T` |
| `Delegate<R(A...)>` | `(A...) -> R` |
| `ArgumentPack` | the rest are `...any` |
| `ValuePack` return | `...any` |
| `Promise<T>` return | what it resolves with |
| `Chunk` return | `(...any) -> ...any` |
| `OwnedValue`, `Value`, anything else | `any` |

A class goes by the name given with `TypeName()`, or otherwise by the last segment of its registered name (`Studio.Sprite` is `Sprite`). A custom codec can give its own type with a static `Describe(std::string &)`.

Types are worked out when a snapshot is built, not when a function is registered, so registering costs nothing extra for them.

## Definitions

`state.Definitions()` renders the symbols as `.d.luau` text, and `luna::GenerateDefinitions(snapshot)` does the same from a snapshot:

```lua
declare extern type Sprite with
    read Area: number
    Width: number
    function Resize(self, arg1: number, arg2: number?): ()
    Move: ((self: Sprite, number) -> ()) & ((self: Sprite, number, number) -> ())
    function IsA(self, arg1: string): boolean
end

declare extern type Player extends Entity with
    Score: number
end

declare Studio: {
    Sprite: {
        new: (number, number) -> Sprite,
        Unit: number,
    },
}

declare Clamp: (number, number, number) -> number
declare Format: (string, ...any) -> string
declare OnChange: ((number) -> ()) -> ()
```

| Registered | Declared as |
| --- | --- |
| A class | A `declare extern type` with its instance members: methods as `function Name(self, ...)`, properties and fields as typed fields, `read` for a property with no setter, and `IsA` |
| A derived class | `extends` its base, listing only members the base does not have |
| A class's static functions and constants | A table at the class's path |
| A function | A function type, such as `(number, string?) -> boolean` |
| An overload set | The intersection of its candidates. For methods, a field of that type with `self` first. |
| An enum | A table of `number`s, or of `EnumItem` objects with `AsObjects`. An `EnumItem` extern type is declared once. |
| A published value | Its type. `RegisterSignal`'s instance is the signal's class. |
| A namespace | A nested table type |
| A name that is a Luau keyword | `["end"]: ...` as a member. A global with that name is left out. |

C++ parameters have no names, so a method's are called `arg1`, `arg2` and so on. Classes come first, bases before the classes that extend them. The output is sorted, so generating twice gives the same text, and it ends without a trailing newline. The tests check that Luau's own parser accepts it.

### Limits

- A parameter that takes a mixed table (`std::pair`, `std::tuple`) is `{any}`.
- A signal's `Wait` is declared as returning nothing. It returns what the signal is fired with, which its C++ signature does not say.
- A `ScriptSignal`'s payload is decided at fire time, so its handlers are `(...any) -> ()`.

## Using the definitions

Write the text to a file your editor reads, for example as a definitions file for `luau-lsp`:

```cpp
std::ofstream("definitions.d.luau") << state.Definitions();
```

Generating definitions for 240 functions and 100 properties takes about 0.4 ms.

---

[← Previous: Serialization](serialization.md) · [Documentation index](README.md) · [Next: Statistics and profiling →](statistics-and-profiling.md)
