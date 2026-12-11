#pragma once

// Turning values into bytes and back: a compact binary form that keeps what a
// Luau table holds (number keys, holes, nesting), and JSON.

#include <luna/state.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace luna {
struct SerializeOptions {
  // Encodes an instance as bytes; nothing (or no function) makes an instance a
  // value that cannot be serialized.
  std::function<std::optional<std::string>(const OwnedValue::InstanceRef &)>
      EncodeInstance;
  // Rebuilds an instance from its class name and the bytes EncodeInstance
  // gave; nothing fails the decode.
  std::function<std::optional<OwnedValue>(std::string_view ClassName,
                                          std::string_view Bytes)>
      DecodeInstance;
  // Tables nest at most this deep.
  std::size_t MaxDepth = 64;
  // Maximum bytes accepted by the binary decoder; zero is no limit.
  std::size_t MaxDecodeBytes = 0;
  // Maximum binary and JSON output bytes. Zero disables either limit.
  std::size_t MaxEncodeBytes = 0;
  std::size_t MaxJsonOutputBytes = 0;
  // Optional JSON input byte and element limits.
  std::size_t MaxJsonBytes = 0;
  std::size_t MaxJsonElements = 0;
};

// The binary form: a versioned header, then the value. Functions, threads and
// foreign userdata cannot be serialized.
[[nodiscard]] Outcome<std::string>
Serialize(const OwnedValue &Value, const SerializeOptions &Options = {});
// Preserves string, number and boolean table keys and sequence holes.
[[nodiscard]] Outcome<OwnedValue>
Deserialize(std::string_view Bytes, const SerializeOptions &Options = {});

// A table with only a sequence is an array, anything else an object (its
// sequence under "1", "2"...), an empty table []. Numbers must be finite.
[[nodiscard]] Outcome<std::string>
ToJson(const OwnedValue &Value, bool Pretty = false,
       const SerializeOptions &Options = {});
[[nodiscard]] Outcome<OwnedValue>
FromJson(std::string_view Text, const SerializeOptions &Options = {});

// Registers, for scripts:
//   serialize.encode(value) -> string      the binary form
//   serialize.decode(string) -> value
//   serialize.tojson(value [, pretty]) -> string
//   serialize.fromjson(string) -> value
// encode and decode work on Luau values directly, so number keys and holes
// survive. A table that contains itself cannot be encoded.
RegistrationResult RegisterSerialization(BindingRegistry Registry,
                                         SerializeOptions Options = {});
} // namespace luna
