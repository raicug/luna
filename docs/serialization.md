# Serialization

Values can be saved and loaded: a compact, versioned binary form that keeps what a Luau table holds, and JSON. Both work on the host's `OwnedValue` and, through a script library, on Luau values directly.

`#include <luna/serialize.hpp>` (or `<luna/luna.hpp>`).

## From the host

```cpp
const luna::Outcome<std::string> bytes = luna::Serialize(value);
const luna::Outcome<luna::OwnedValue> back = luna::Deserialize(bytes.Value());

const luna::Outcome<std::string> text = luna::ToJson(value, /*Pretty=*/true);
const luna::Outcome<luna::OwnedValue> parsed = luna::FromJson(R"({"a": [1, 2]})");
```

Each returns an `Outcome` that carries the error when it fails.

## From scripts

```cpp
luna::RegisterSerialization(registry);
```

| Script call | Meaning |
| --- | --- |
| `serialize.encode(value)` | The binary form, as a string |
| `serialize.decode(string)` | The value back |
| `serialize.tojson(value [, pretty])` | JSON text |
| `serialize.fromjson(string)` | The value JSON describes |

```lua
local save = serialize.encode({level = 3, inventory = {"sword", "key"}, [42] = true})
local loaded = serialize.decode(save)
```

`encode` and `decode` work on Luau values directly, so number keys outside the sequence, boolean keys and holes come back as they were.

## The binary form

Two bytes, `LS`, and a version byte, then one value: nil, a boolean, a number (8 bytes), a string, a table (its sequence, then its other keys and values) or an instance. It is the same on every platform.

| Value | Serializes |
| --- | --- |
| nil, booleans, numbers, strings | Yes |
| Tables | Yes, keys that are strings, numbers or booleans. A table reached twice is written twice; one that contains itself is an error (`cannot serialize a table that contains itself`). |
| Instances | Through `SerializeOptions::EncodeInstance` and `DecodeInstance`, below |
| Functions, threads, other userdata | No: an error names the type |

Tables nest at most `SerializeOptions::MaxDepth` deep (64). Data that is not luna's, is from another version of the format, or is cut short is refused. An `OwnedValue` keeps string keys only, so `Deserialize` turns a number key outside a sequence into its text, as reading a table into an `OwnedValue` does; decoding in a script keeps it a number.

### Instances

```cpp
luna::SerializeOptions options;
options.EncodeInstance = [](const luna::OwnedValue::InstanceRef &ref)
    -> std::optional<std::string> {
  if (ref.ClassName != "Item" || !ref.Object) return std::nullopt;
  return static_cast<const Item *>(ref.Object.get())->Save();
};
options.DecodeInstance = [](std::string_view className, std::string_view bytes)
    -> std::optional<luna::OwnedValue> {
  if (className != "Item") return std::nullopt;
  return luna::OwnedValue::Instance<Item>(std::make_shared<Item>(Item::Load(bytes)));
};
luna::RegisterSerialization(registry, options);
```

The encoder sees the instance as an `InstanceRef`; `Object` is set for an instance the host shares (`shared_ptr`). The class name and the bytes are written; the decoder rebuilds an `OwnedValue` from them. Returning nothing from either fails the call.

## JSON

| Luau | JSON |
| --- | --- |
| A table with only a sequence | An array |
| Any other table | An object; its sequence under `"1"`, `"2"`... and number keys as text |
| An empty table | `[]` |
| nil | `null` |
| A number | A number; an integer is written without a fraction. NaN and infinities are an error. |

Reading, an object becomes a table with string keys, an array a sequence (a `null` in it a hole), and a `null` field is left out. Strings are UTF-8, with `\u` escapes, surrogate pairs included, decoded.

## Costs

Nothing until called. Encoding and decoding a 43-field table from a script takes about 9 µs.

---

[← Previous: Values and conversion](values-and-conversion.md) · [Documentation index](README.md) · [Next: Namespaces, constants and enums →](namespaces-constants-and-enums.md)
