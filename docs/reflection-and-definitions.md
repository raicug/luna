# Reflection and definitions

Everything registered is described by a list of symbols. You can walk it for an autocomplete palette, take an immutable copy that outlives the state, or render it as a `.d.luau` file for editors.

## Symbols

```cpp
for (const luna::Symbol &entry : state.Symbols()) {
  std::printf("%-40s %d\n", entry.QualifiedName().c_str(), (int)entry.Kind());
}
```

| Member | Meaning |
| --- | --- |
| `Name()` | The last segment: `Area` |
| `QualifiedName()` | The full path: `Studio.Sprite.Area` |
| `Kind()` | A `SymbolKind` |
| `Arity()` | How many arguments the callable takes, or `-1` when unknown. A method's receiver is not counted. |
| `Required()` | How many of them cannot be omitted, or `-1` |
| `Type()` | Its Luau types, as a `SymbolType`, or null; see [Types](#types) |

### SymbolKind

| Kind | A |
| --- | --- |
| `Function` | Namespace or root function |
| `Method`, `StaticMethod`, `Factory` | Class members |
| `Property`, `Field` | Data members |
| `Class` | A registered class |
| `Enumeration`, `Enumerator`, `EnumeratorAlias` | An enum, its values, and its aliases |
| `Constant` | A constant, a class constant, or a published value |
| `Namespace` | A namespace table |
| `OverloadSet` | A name registered more than once |

A derived class lists its inherited members alongside its own, so a palette for `Player` shows what it got from `Entity`.

## Snapshots

`state.Symbols()` is a view of the list as of now. `state.Reflection()` returns a `ReflectionSnapshot`, an immutable copy that owns its strings:

```cpp
luna::ReflectionSnapshot snapshot = state.Reflection();
// later, even after more registration, and after the state is gone:
for (const luna::Symbol &entry : snapshot.Symbols()) { /* ... */ }
```

A snapshot is thread-safe to read. Taking one while another thread commits is also safe: the symbol list is guarded.

## Types

`entry.Type()` returns what luna knows of a symbol's Luau type, or null when it knows nothing (a namespace, an enum). Every string is Luau type syntax, with a registered class written as its type name.

| `SymbolType` member | Meaning |
| --- | --- |
| `Parameters` | A callable's parameter types, the receiver of a method left out. One that may be omitted ends in `?`. |
| `Variadic` | The callable takes any number of further arguments (an `ArgumentPack`) |
| `Returns` | `()` for nothing, a type, `(number, string)` for several values, `...any` for a `ValuePack` |
| `Method` | Called with `:`; true for a method and an overload set of methods |
| `Value`, `ReadOnly` | The type of a property, field, constant or enumerator, and whether a property has no setter |
| `Overloads` | Each candidate of an overload set, in registration order |
| `TypeName`, `Base` | A class's type name and its base's |

The types come from the C++ signatures:

| C++ | Luau |
| --- | --- |
| `bool` | `boolean` |
| a number or an enum | `number` |
| `std::string`, `std::string_view` | `string` |
| `std::optional<T>` | `T?`; as a trailing parameter it may be omitted |
| `std::vector<T>` | `{T}` |
| `std::map<K, V>`, `std::unordered_map<K, V>` | `{[K]: V}` |
| `std::pair`, `std::tuple` | `{any}` as a parameter; several values as a return |
| a registered class, by value, reference or `shared_ptr` | its type name; a pointer or `shared_ptr` return may be `nil`, so `T?` |
| `Delegate<R(A...)>` | `(A...) -> R` |
| `ArgumentPack` | the rest are `...any` |
| `ValuePack` return | `...any` |
| `Promise<T>` return | what it resolves with |
| `Chunk` return | `(...any) -> ...any` |
| `OwnedValue`, `Value`, anything else | `any` |

A class goes by the name `TypeName()` gave it, or else by the last segment of its registered name (`Studio.Sprite` is `Sprite`). A custom codec can declare its own type with a static `Describe(std::string &)`.

Describing a signature runs when a snapshot is built, not when a callable registers, so registering pays nothing for it.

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

| Rule | Result |
| --- | --- |
| A class | A `declare extern type` with its instance members: methods as `function Name(self, ...)`, properties and fields as typed fields, `read` for a property with no setter, and `IsA` |
| A derived class | `extends` its base, and lists only the members the base does not have |
| A class's statics | Factories, static methods and constants in a table at the class's path |
| A callable | A function type, `(number, string?) -> boolean` |
| An overload set | The intersection of its candidates; for methods, a field of that type with `self` first |
| An enum | A table of `number`s, or of `EnumItem` objects with `AsObjects` (an `EnumItem` extern type is declared once) |
| A published value | Its type: `RegisterSignal`'s instance is the signal's class |
| A namespace | A nested table type |
| A name that is a Luau keyword | Written `["end"]: ...` as a member; a global of that name is left out |

Parameters have no names in C++, so a method's are called `arg1`, `arg2` and so on. Classes come first, bases before the classes that extend them. The output is sorted and deterministic, so generating twice gives the same text, and it ends without a trailing newline. The tests check that Luau's own parser accepts it.

### Limits of the output

- A parameter that takes a table of mixed values (`std::pair`, `std::tuple`) is `{any}`.
- A signal's `Wait` is declared as returning nothing, because it returns what the signal is fired with, which its C++ signature does not say.
- A `ScriptSignal`'s payload is dynamic, so its handlers are `(...any) -> ()`.

## Using it

Write the text to a file your editor reads, for example as a `.d.luau` definitions file for `luau-lsp`:

```cpp
std::ofstream("definitions.d.luau") << state.Definitions();
```

---

[← Previous: Errors and results](errors-and-results.md) · [Documentation index](README.md) · [Next: Statistics and profiling →](statistics-and-profiling.md)
