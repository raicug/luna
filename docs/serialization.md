# Serialization

Values can be saved and loaded in two forms: a compact, versioned binary form that keeps everything a Luau table can hold, and JSON. Both work on the host's `OwnedValue` and, through a script library, on Luau values directly. This page covers the host calls, the script library, the binary form, instances, and JSON.

```cpp
luna::RegisterSerialization(registry);
```

```lua
local save = serialize.encode({level = 3, inventory = {"sword", "key"}, [42] = true})
local loaded = serialize.decode(save)
print(loaded.level, loaded.inventory[2], loaded[42])   --> 3   key   true
```

`#include <luna/serialize.hpp>`, or `<luna/luna.hpp>`.

## From the host

```cpp
const luna::Outcome<std::string> bytes = luna::Serialize(value);
const luna::Outcome<luna::OwnedValue> back = luna::Deserialize(bytes.Value());

const luna::Outcome<std::string> text = luna::ToJson(value, /*Pretty=*/true);
const luna::Outcome<luna::OwnedValue> parsed = luna::FromJson(R"({"a": [1, 2]})");
```

| Call | What it does |
| --- | --- |
| `Serialize(value[, options])` | The binary form of an `OwnedValue` |
| `Deserialize(bytes[, options])` | The `OwnedValue` back |
| `ToJson(value[, pretty[, options]])` | JSON text. `pretty` adds new lines and two-space indents; options can limit output size. |
| `FromJson(text)` | The value JSON describes |
| `RegisterSerialization(registry[, options])` | Registers the `serialize` library for scripts |

Each returns an `Outcome`, which carries the error when it fails.

## From scripts

| Script call | What it does |
| --- | --- |
| `serialize.encode(value)` | The binary form, as a string |
| `serialize.decode(string)` | The value back |
| `serialize.tojson(value[, pretty])` | JSON text |
| `serialize.fromjson(string)` | The value JSON describes |

`encode` and `decode` work on Luau values directly, so number keys outside the sequence, boolean keys and holes come back exactly as they were. A failure raises an error the script can catch with `pcall`.

## The binary form

Two bytes, `LS`, then a version byte, then one value: `nil`, a boolean, a number (8 bytes), a string, a table (its sequence, then its other keys and values) or an instance. The layout is the same on every platform.

| Value | Serialized |
| --- | --- |
| `nil`, booleans, numbers, strings | Yes |
| Tables | Yes, with keys that are strings, numbers or booleans. A table reached twice is written twice. A table that contains itself is an error. |
| Instances | Through `EncodeInstance` and `DecodeInstance`, below |
| Functions, threads, other userdata | No. The error names the type. |

| Option | Default | Meaning |
| --- | --- | --- |
| `EncodeInstance` | none | Turns an instance into bytes, or returns nothing to refuse it |
| `DecodeInstance` | none | Rebuilds an instance from its class name and those bytes, or returns nothing to refuse |
| `MaxDepth` | 64 | How deep tables may nest |
| `MaxDecodeBytes` | 0, unlimited | Maximum binary input bytes accepted |
| `MaxEncodeBytes` | 0, unlimited | Maximum binary output bytes written |
| `MaxJsonOutputBytes` | 0, unlimited | Maximum JSON output bytes written, including escaping |
| `MaxJsonBytes` | 0, unlimited | Maximum JSON input bytes accepted |
| `MaxJsonElements` | 0, unlimited | Maximum JSON values parsed, including the root |

Data that is not luna's, comes from another version of the format, is cut short or has bytes left over is refused. An `OwnedValue` keeps string fields, numeric keys and boolean keys separately, so `Deserialize` preserves all three without collisions.

## Instances

```cpp
luna::SerializeOptions options;
options.EncodeInstance = [](const luna::OwnedValue::InstanceRef &ref)
    -> std::optional<std::string> {
  if (ref.ClassName != "Item" || !ref.Object)
    return std::nullopt;
  return static_cast<const Item *>(ref.Object.get())->Save();
};
options.DecodeInstance = [](std::string_view className, std::string_view bytes)
    -> std::optional<luna::OwnedValue> {
  if (className != "Item")
    return std::nullopt;
  return luna::OwnedValue::Instance<Item>(std::make_shared<Item>(Item::Load(bytes)));
};
luna::RegisterSerialization(registry, options);
```

The encoder sees the instance as an `InstanceRef`. `Object` is set for an instance the host shares (made from a `std::shared_ptr`), so only shared instances can be read this way. The class name and the bytes are written, and the decoder rebuilds an `OwnedValue` from them. Returning nothing from either fails the whole call.

## JSON

| Luau | JSON |
| --- | --- |
| A table with only a sequence | An array |
| Any other table | An object, with its sequence under `"1"`, `"2"` and so on, and number and boolean keys as text |
| An empty table | `[]` |
| `nil` | `null` |
| A number | A number. A whole number is written without a fraction. NaN and the infinities are an error. |
| A string | A string, with `"`, `\` and control characters escaped |

Reading JSON, an object becomes a table with string keys and an array becomes a sequence, with a `null` in it as a hole. A `null` field is left out. Strings are UTF-8, and `\u` escapes, surrogate pairs included, are decoded. JSON nested more than 256 deep is refused.

A script's `tojson` refuses a table that contains itself, a function or instance anywhere in the value, and different keys that would become the same string in JSON (such as `[1]` and `["1"]`). Keys with embedded NUL bytes are escaped rather than truncated. JSON numbers are read and written independently of the process numeric locale. Pass `SerializeOptions` to `FromJson` to enforce JSON byte and element limits, or to `RegisterSerialization` to enforce them in scripts. Malformed binary keys, including NaN, return errors rather than escaping as host exceptions.

## What it costs

Nothing until called. Encoding and decoding a 43-field table from a script takes about 9 µs.

---

[← Previous: Errors and results](errors-and-results.md) · [Documentation index](README.md) · [Next: Reflection and definitions →](reflection-and-definitions.md)
