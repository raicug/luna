# Values and conversion

Most values cross between C++ and Luau without you writing any conversion code: a parameter of type `double` reads a number, a `std::vector<std::string>` return becomes a table. This page lists every type luna converts, and the three carriers for values whose shape is only known at runtime: `Value`, `OwnedValue` and `ValuePack`.

```cpp
registry.Register("Stats", [](std::vector<double> samples) {
  luna::OwnedValue result = luna::OwnedValue::Table();
  double total = 0.0;
  for (double s : samples)
    total += s;
  result.SetField("count", static_cast<double>(samples.size()));
  result.SetField("mean", samples.empty() ? 0.0 : total / samples.size());
  return result;
});
```

```lua
local s = Stats({1, 2, 3})
print(s.count, s.mean)   --> 3   2
```

## The conversion table

| C++ type | Read from a script | Written to a script |
| --- | --- | --- |
| `bool` | a boolean | a boolean |
| integers, `float`, `double` | a number | a number |
| an enum | a number | a number |
| `std::string`, `std::string_view` | a string | a string |
| `std::optional<T>` | `T`, or `nil` or nothing | `T`, or nothing (`nil` inside a container) |
| `std::vector<T>` | a table, read `1..#t` in order | a table |
| `std::map<K, V>`, `std::unordered_map<K, V>` | a table | a table |
| `std::pair<A, B>`, `std::tuple<...>` | a table with that many elements | several values when returned directly, else a table |
| a registered class `T` | an instance | a new instance |
| `luna::Delegate<R(A...)>` | a function | not writable |
| `luna::OwnedValue` | any value | any value |
| `luna::ValuePack` | not readable | as many values as it holds |

Containers nest. `std::map<std::string, std::vector<std::tuple<double, Sprite>>>` is a valid parameter and a valid return.

## Numbers

Luau numbers are doubles. Two things follow:

- An integer parameter refuses a fraction and a value outside its range. The check is exact: for a 64-bit integer, 2^63 is one past the largest value and is refused. `NaN` and the infinities are always refused.
- An integer above 2^53 loses precision on the way in and out. A 64-bit id or hash should travel as a string.

## Map keys

A `std::map<std::string, V>` parameter accepts a table with number keys. luna reads each key from a copy, so the table walk is not disturbed, and the number becomes its text: `{[1] = 2}` gives the key `"1"`.

## Value

`ArgumentPack::View(i)` returns a `Value`: a read-only view of an argument that is still on the VM's stack. It costs nothing to make and is valid only while the call runs.

```cpp
const luna::Value v = args.View(0);
switch (v.Category()) {
case luna::ValueCategory::Number: use(v.AsNumber()); break;
case luna::ValueCategory::String: use(v.AsString()); break;
default: break;
}
```

| Call | What it does |
| --- | --- |
| `Category()` | `None`, `Nil`, `Boolean`, `Number`, `String`, `Table`, `Userdata`, `Function` or `Thread` |
| `IsNil()`, `IsNumber()`, `IsString()`, `IsBoolean()`, `IsTable()`, `IsUserdata()`, `IsFunction()` | Tests the category |
| `AsNumber(fallback)`, `AsBoolean(fallback)` | The value, or `fallback` when it is something else |
| `AsString()` | The string, as a view into the VM's memory, or empty |

## OwnedValue

An `OwnedValue` owns everything it holds. Use it to build a result whose shape is decided at runtime, or to keep a script value after the call returns. `ArgumentPack::At(i)` returns one.

```cpp
luna::OwnedValue list = luna::OwnedValue::Table();
list.Append(1).Append("two").Append(luna::OwnedValue::Instance<Sprite>(Sprite{}));
list.SetField("count", 3);
return list;
```

### Making one

| Call | Makes |
| --- | --- |
| `OwnedValue()`, `Nil()` | `nil` |
| `OwnedValue(true)`, `Boolean(b)` | a boolean |
| `OwnedValue(1.5)`, any integer, `Number(n)` | a number |
| `OwnedValue("x")`, `Text(sv)` | a string |
| `Table()` | an empty table |
| `Instance<T>(value)`, `Instance<T>(std::shared_ptr<T>)` | an instance of the registered class `T` |
| `Append(value)` | Adds to the table's sequence. Returns the table, so calls chain. |
| `SetField(name, value)` | Adds or replaces a named field. Returns the table. |

Tables are copy-on-write. Copying an `OwnedValue` is cheap, and adding to a copy leaves the original alone. Setting the same field again replaces its value without introducing a duplicate key.

### Reading one

| Call | What it does |
| --- | --- |
| `Kind()` | The `ValueCategory` |
| `IsNil()`, `IsNumber()`, `IsString()`, `IsBoolean()`, `IsTable()`, `IsInstance()` | Tests the kind |
| `AsNumber(fallback)`, `AsBoolean(fallback)`, `AsString()` | The value, or the fallback |
| `ToNumber()`, `ToBoolean()` | The value as a `std::optional` |
| `ToText()` | A string, number or boolean as text; nothing for the rest |
| `Size()`, `Element(i)` | The table's sequence |
| `FieldCount()`, `FieldName(i)`, `Field(name)` | The table's string fields |
| `KeyCount()`, `KeyAt(i)`, `KeyValue(i)` | Numeric and boolean keys and their values |
| `SetKey(key, value)` | Adds or replaces a numeric or boolean key |
| `AsTable()` | The table itself, as an `OwnedTable` with `Items`, `Fields` and `Keys` |
| `FromTable(OwnedTable)` | Creates a table from pre-collected entries, without repeated searches; callers should supply unique keys |
| `AsInstance()` | For an instance: its class name, its `tostring` text, whether it is still usable, and the object when the host shares it |

### What a script value becomes

| Script value | `OwnedValue` |
| --- | --- |
| `nil`, a boolean, a number, a string | the same |
| a table | The sequence `1..#t` keeps its positions, holes included, as items. String fields and numeric or boolean keys outside the sequence remain distinct. |
| a shared instance (made from a `std::shared_ptr<T>` or `Instance<T>`) | the same instance, which can go back into a script |
| an instance the script owns, or a borrowed one | a description: class name, text and address. It cannot go back into a script. |
| a function, a thread | its category only |

Tables nest at most 32 deep when read this way. A deeper table, or one that contains itself, reads as empty past that depth by default. With `StateOptions::StrictValueConversion = true`, these cases return errors instead of losing data. Multiple references to the same completed subtable share one host-owned table rather than duplicating its contents. `StateOptions` provides byte and element limits on conversions, separate from the VM's memory limit. To save a script's values exactly, use [serialization](serialization.md).

Passing an instance of a class that was never registered into a script fails the call with `an instance of a class that is not registered cannot be passed to Lua`.

## ValuePack

A `ValuePack` is an ordered list of `OwnedValue`s. Returned from a function, it gives the script that many values. `Chunk::Call` takes one as its arguments, and `TaskHandle::Results()` returns one.

```cpp
luna::ValuePack pack;
pack.Append(1).Append("two");
return pack;   // the script gets two values
```

| Call | What it does |
| --- | --- |
| `Append(value)` | Adds a value |
| `Size()`, `Empty()` | How many it holds |
| `At(i)` | The value at `i`, or `nil` past the end |
| `Values()` | The underlying `std::vector<OwnedValue>` |

## Custom types

A type luna does not know can be given a codec by specialising `luna::detail::CustomCodec`:

```cpp
template <> struct luna::detail::CustomCodec<Money, void> {
  static constexpr bool Enabled = true;
  static bool Read(lua_State *L, int index, Money &out, ArgError &error);
  static int Write(lua_State *L, const Money &value);   // pushes, returns the count
  static bool Accepts(lua_State *L, int index);         // optional: the strict test overloads use
  static void Describe(std::string &out);               // optional: its Luau type, for definitions
};
```

`Delegate`, `Chunk`, `Promise` and `Handle` are all written this way. A codec is the one place your code touches a Luau type.

---

[← Previous: Registering functions](registering-functions.md) · [Documentation index](README.md) · [Next: Namespaces, constants and enums →](namespaces-constants-and-enums.md)
