#include "runtime.hpp"

#include <luna/serialize.hpp>

#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <limits>
#include <locale>
#include <stdexcept>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace luna {
namespace detail {
namespace {
// Version 1: "LS", the version byte, then one value.
constexpr char kMagic[2] = {'L', 'S'};
constexpr unsigned char kVersion = 1;

enum Tag : unsigned char {
  kNil = 0,
  kFalse = 1,
  kTrue = 2,
  kNumber = 3,
  kString = 4,
  kTable = 5,
  kInstance = 6,
};

bool Room(const std::string &Out, std::size_t Added,
          const SerializeOptions &Options, std::string &Error) {
  if (Options.MaxEncodeBytes != 0 &&
      (Added > Options.MaxEncodeBytes ||
       Out.size() > Options.MaxEncodeBytes - Added)) {
    Error = "the encoded output exceeds its byte limit";
    return false;
  }
  return true;
}

bool PutByte(std::string &Out, unsigned char Byte,
             const SerializeOptions &Options, std::string &Error) {
  if (!Room(Out, 1, Options, Error))
    return false;
  Out += static_cast<char>(Byte);
  return true;
}

std::size_t VarintBytes(std::uint64_t Value) {
  std::size_t Count = 1;
  while (Value >= 0x80) {
    Value >>= 7;
    ++Count;
  }
  return Count;
}

bool PutVarint(std::string &Out, std::uint64_t Value,
               const SerializeOptions &Options, std::string &Error) {
  if (!Room(Out, VarintBytes(Value), Options, Error))
    return false;
  while (Value >= 0x80) {
    Out += static_cast<char>((Value & 0x7F) | 0x80);
    Value >>= 7;
  }
  Out += static_cast<char>(Value);
  return true;
}

bool PutNumber(std::string &Out, double Value,
               const SerializeOptions &Options, std::string &Error) {
  if (!Room(Out, 8, Options, Error))
    return false;
  std::uint64_t Bits = 0;
  std::memcpy(&Bits, &Value, sizeof(Bits));
  for (int Byte = 0; Byte < 8; ++Byte)
    Out += static_cast<char>((Bits >> (Byte * 8)) & 0xFF);
  return true;
}

bool PutString(std::string &Out, std::string_view Text,
               const SerializeOptions &Options, std::string &Error) {
  const std::size_t Prefix = VarintBytes(Text.size());
  if (!Room(Out, Prefix, Options, Error))
    return false;
  if (Options.MaxEncodeBytes != 0 &&
      Text.size() > Options.MaxEncodeBytes - Out.size() - Prefix) {
    Error = "the encoded output exceeds its byte limit";
    return false;
  }
  if (!PutVarint(Out, Text.size(), Options, Error))
    return false;
  Out.append(Text.data(), Text.size());
  return true;
}

struct Cursor {
  const unsigned char *At;
  const unsigned char *End;

  bool Byte(unsigned char &Out) {
    if (At == End)
      return false;
    Out = *At++;
    return true;
  }
  bool Varint(std::uint64_t &Out) {
    Out = 0;
    for (int Shift = 0; Shift < 64; Shift += 7) {
      unsigned char Piece = 0;
      if (!Byte(Piece) || (Shift == 63 && Piece > 1))
        return false;
      Out |= static_cast<std::uint64_t>(Piece & 0x7F) << Shift;
      if ((Piece & 0x80) == 0)
        return true;
    }
    return false;
  }
  bool Number(double &Out) {
    if (End - At < 8)
      return false;
    std::uint64_t Bits = 0;
    for (int Byte = 0; Byte < 8; ++Byte)
      Bits |= static_cast<std::uint64_t>(At[Byte]) << (Byte * 8);
    At += 8;
    std::memcpy(&Out, &Bits, sizeof(Out));
    return true;
  }
  bool String(std::string_view &Out) {
    std::uint64_t Length = 0;
    if (!Varint(Length) || Length > static_cast<std::uint64_t>(End - At))
      return false;
    Out = std::string_view(reinterpret_cast<const char *>(At),
                           static_cast<std::size_t>(Length));
    At += Length;
    return true;
  }
  // A count of things each at least one byte long, so a corrupt count cannot
  // make a huge allocation.
  bool Count(std::uint64_t &Out) {
    return Varint(Out) && Out <= static_cast<std::uint64_t>(End - At);
  }
};

std::string KeyText(double Key) {
  char Buffer[64];
  const auto Printed =
      std::to_chars(Buffer, Buffer + sizeof(Buffer), Key,
                    std::chars_format::general, 17);
  return Printed.ec == std::errc{} ? std::string(Buffer, Printed.ptr)
                                   : std::string();
}

// OwnedValue to bytes ----------------------------------------------------------

bool EncodeOwned(const OwnedValue &Value, std::string &Out,
                 const SerializeOptions &Options, std::size_t Depth,
                 std::string &Error) {
  switch (Value.Kind()) {
  case ValueCategory::None:
  case ValueCategory::Nil:
    return PutByte(Out, kNil, Options, Error);
  case ValueCategory::Boolean:
    return PutByte(Out, Value.AsBoolean() ? kTrue : kFalse,
                   Options, Error);
  case ValueCategory::Number:
    return PutByte(Out, kNumber, Options, Error) &&
           PutNumber(Out, Value.AsNumber(), Options, Error);
  case ValueCategory::String:
    return PutByte(Out, kString, Options, Error) &&
           PutString(Out, Value.AsString(), Options, Error);
  case ValueCategory::Table: {
    if (Depth >= Options.MaxDepth) {
      Error = "tables nest too deeply to serialize";
      return false;
    }
    const OwnedTable *Table = Value.AsTable();
    if (!PutByte(Out, kTable, Options, Error) ||
        !PutVarint(Out, Table ? Table->Items.size() : 0, Options, Error))
      return false;
    if (Table)
      for (const OwnedValue &Item : Table->Items)
        if (!EncodeOwned(Item, Out, Options, Depth + 1, Error))
          return false;
    if (!PutVarint(Out, Table ? Table->Fields.size() + Table->Keys.size() : 0,
                   Options, Error))
      return false;
    if (Table) {
      for (const OwnedTable::Entry &Field : Table->Fields) {
        if (!PutByte(Out, kString, Options, Error) ||
            !PutString(Out, Field.Key, Options, Error) ||
            !EncodeOwned(Field.Value, Out, Options, Depth + 1, Error))
          return false;
      }
      for (const OwnedTable::KeyedEntry &Field : Table->Keys)
        if (!EncodeOwned(Field.Key, Out, Options, Depth + 1, Error) ||
            !EncodeOwned(Field.Value, Out, Options, Depth + 1, Error))
          return false;
    }
    return true;
  }
  case ValueCategory::Userdata: {
    const OwnedValue::InstanceRef *Ref = Value.AsInstance();
    std::optional<std::string> Bytes;
    if (Ref && Options.EncodeInstance)
      Bytes = Options.EncodeInstance(*Ref);
    if (!Bytes) {
      Error = "cannot serialize an instance of " +
              (Ref && !Ref->ClassName.empty() ? Ref->ClassName
                                              : std::string("a class"));
      return false;
    }
    return PutByte(Out, kInstance, Options, Error) &&
           PutString(Out, Ref->ClassName, Options, Error) &&
           PutString(Out, *Bytes, Options, Error);
  }
  case ValueCategory::Function:
    Error = "cannot serialize a function";
    return false;
  case ValueCategory::Thread:
    Error = "cannot serialize a thread";
    return false;
  }
  Error = "cannot serialize this value";
  return false;
}

bool DecodeOwned(Cursor &In, OwnedValue &Out, const SerializeOptions &Options,
                 std::size_t Depth, std::string &Error) {
  unsigned char Kind = 0;
  if (!In.Byte(Kind)) {
    Error = "the data ends early";
    return false;
  }
  switch (Kind) {
  case kNil:
    Out = OwnedValue();
    return true;
  case kFalse:
  case kTrue:
    Out = OwnedValue::Boolean(Kind == kTrue);
    return true;
  case kNumber: {
    double Number = 0.0;
    if (!In.Number(Number))
      break;
    Out = OwnedValue::Number(Number);
    return true;
  }
  case kString: {
    std::string_view Text;
    if (!In.String(Text))
      break;
    Out = OwnedValue::Text(Text);
    return true;
  }
  case kTable: {
    if (Depth >= Options.MaxDepth) {
      Error = "tables nest too deeply to deserialize";
      return false;
    }
    std::uint64_t Items = 0;
    if (!In.Count(Items))
      break;
    OwnedTable Table;
    Table.Items.reserve(static_cast<std::size_t>(Items));
    for (std::uint64_t Index = 0; Index < Items; ++Index) {
      OwnedValue Item;
      if (!DecodeOwned(In, Item, Options, Depth + 1, Error))
        return false;
      Table.Items.push_back(std::move(Item));
    }
    std::uint64_t Pairs = 0;
    if (!In.Count(Pairs))
      break;
    std::unordered_map<std::string, std::size_t> Fields;
    std::unordered_map<double, std::size_t> Numbers;
    std::size_t Booleans[2] = {std::size_t(-1), std::size_t(-1)};
    for (std::uint64_t Index = 0; Index < Pairs; ++Index) {
      OwnedValue Key;
      OwnedValue Field;
      if (!DecodeOwned(In, Key, Options, Depth + 1, Error) ||
          !DecodeOwned(In, Field, Options, Depth + 1, Error))
        return false;
      if (Key.IsString()) {
        const std::string Name(Key.AsString());
        const auto [Found, Added] =
            Fields.emplace(Name, Table.Fields.size());
        if (Added)
          Table.Fields.push_back({Name, std::move(Field)});
        else
          Table.Fields[Found->second].Value = std::move(Field);
      } else if (Key.IsNumber()) {
        const double Number = Key.AsNumber();
        if (std::isnan(Number)) {
          Error = "a table key cannot be NaN";
          return false;
        }
        const auto [Found, Added] =
            Numbers.emplace(Number, Table.Keys.size());
        if (Added)
          Table.Keys.push_back({std::move(Key), std::move(Field)});
        else
          Table.Keys[Found->second].Value = std::move(Field);
      } else if (Key.IsBoolean()) {
        const int Boolean = Key.AsBoolean() ? 1 : 0;
        if (Booleans[Boolean] == std::size_t(-1)) {
          Booleans[Boolean] = Table.Keys.size();
          Table.Keys.push_back({std::move(Key), std::move(Field)});
        } else {
          Table.Keys[Booleans[Boolean]].Value = std::move(Field);
        }
      } else {
        Error = "a table key is not a string, number or boolean";
        return false;
      }
    }
    Out = OwnedValue::FromTable(std::move(Table));
    return true;
  }
  case kInstance: {
    std::string_view ClassName;
    std::string_view Bytes;
    if (!In.String(ClassName) || !In.String(Bytes))
      break;
    std::optional<OwnedValue> Rebuilt;
    if (Options.DecodeInstance)
      Rebuilt = Options.DecodeInstance(ClassName, Bytes);
    if (!Rebuilt) {
      Error = "cannot deserialize an instance of " + std::string(ClassName);
      return false;
    }
    Out = std::move(*Rebuilt);
    return true;
  }
  default:
    Error = "the data has an unknown value tag";
    return false;
  }
  Error = "the data ends early";
  return false;
}

// Luau values to bytes and back ------------------------------------------------

bool EncodeLua(lua_State *L, int Index, std::string &Out,
               const SerializeOptions &Options, std::vector<const void *> &Path,
               std::string &Error) {
  switch (lua_type(L, Index)) {
  case LUA_TNIL:
    return PutByte(Out, kNil, Options, Error);
  case LUA_TBOOLEAN:
    return PutByte(Out, lua_toboolean(L, Index) ? kTrue : kFalse,
                   Options, Error);
  case LUA_TNUMBER:
    return PutByte(Out, kNumber, Options, Error) &&
           PutNumber(Out, lua_tonumber(L, Index), Options, Error);
  case LUA_TSTRING: {
    std::size_t Length = 0;
    const char *Text = lua_tolstring(L, Index, &Length);
    return PutByte(Out, kString, Options, Error) &&
           PutString(Out, std::string_view(Text, Length), Options, Error);
  }
  case LUA_TUSERDATA: {
    const Object *Instance = CheckedObject(L, Index);
    if (!Instance) {
      Error = "cannot serialize a userdata luna did not make";
      return false;
    }
    const OwnedValue Described = ArgumentPack(static_cast<void *>(L), Index, 1).At(0);
    return EncodeOwned(Described, Out, Options, Path.size(), Error);
  }
  case LUA_TTABLE: {
    const void *Identity = lua_topointer(L, Index);
    if (std::find(Path.begin(), Path.end(), Identity) != Path.end()) {
      Error = "cannot serialize a table that contains itself";
      return false;
    }
    if (Path.size() >= Options.MaxDepth) {
      Error = "tables nest too deeply to serialize";
      return false;
    }
    if (!lua_checkstack(L, 4)) {
      Error = "the stack is full";
      return false;
    }
    const int Table = Index < 0 ? lua_gettop(L) + Index + 1 : Index;
    Path.push_back(Identity);
    const int Length = static_cast<int>(lua_objlen(L, Table));
    if (!PutByte(Out, kTable, Options, Error) ||
        !PutVarint(Out, static_cast<std::uint64_t>(Length), Options, Error))
      return false;
    for (int Position = 1; Position <= Length; ++Position) {
      lua_rawgeti(L, Table, Position);
      const bool Ok = EncodeLua(L, -1, Out, Options, Path, Error);
      lua_pop(L, 1);
      if (!Ok)
        return false;
    }
    // The rest, written apart because their count comes first.
    std::string Rest;
    std::uint64_t Pairs = 0;
    lua_pushnil(L);
    while (lua_next(L, Table) != 0) {
      const int KeyType = lua_type(L, -2);
      bool InSequence = false;
      if (KeyType == LUA_TNUMBER) {
        const double Key = lua_tonumber(L, -2);
        InSequence = Key >= 1.0 && Key <= Length && std::floor(Key) == Key;
      } else if (KeyType != LUA_TSTRING && KeyType != LUA_TBOOLEAN) {
        lua_pop(L, 2);
        Error = "cannot serialize a table key that is not a string, number or "
                "boolean";
        return false;
      }
      if (!InSequence) {
        const bool Ok = EncodeLua(L, -2, Rest, Options, Path, Error) &&
                        EncodeLua(L, -1, Rest, Options, Path, Error);
        if (!Ok) {
          lua_pop(L, 2);
          return false;
        }
        ++Pairs;
      }
      lua_pop(L, 1);
    }
    if (!PutVarint(Out, Pairs, Options, Error) ||
        !Room(Out, Rest.size(), Options, Error))
      return false;
    Out += Rest;
    Path.pop_back();
    return true;
  }
  default:
    Error = std::string("cannot serialize a ") +
            lua_typename(L, lua_type(L, Index));
    return false;
  }
}

bool DecodeLua(lua_State *L, Cursor &In, const SerializeOptions &Options,
               std::size_t Depth, std::string &Error) {
  if (!lua_checkstack(L, 4)) {
    Error = "the stack is full";
    return false;
  }
  unsigned char Kind = 0;
  if (!In.Byte(Kind)) {
    Error = "the data ends early";
    return false;
  }
  switch (Kind) {
  case kNil:
    lua_pushnil(L);
    return true;
  case kFalse:
  case kTrue:
    lua_pushboolean(L, Kind == kTrue);
    return true;
  case kNumber: {
    double Number = 0.0;
    if (!In.Number(Number))
      break;
    lua_pushnumber(L, Number);
    return true;
  }
  case kString: {
    std::string_view Text;
    if (!In.String(Text))
      break;
    lua_pushlstring(L, Text.data(), Text.size());
    return true;
  }
  case kTable: {
    if (Depth >= Options.MaxDepth) {
      Error = "tables nest too deeply to deserialize";
      return false;
    }
    std::uint64_t Items = 0;
    if (!In.Count(Items))
      break;
    if (Items > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
      Error = "the table has too many elements";
      return false;
    }
    lua_createtable(L, static_cast<int>(Items), 0);
    for (std::uint64_t Index = 0; Index < Items; ++Index) {
      if (!DecodeLua(L, In, Options, Depth + 1, Error))
        return false;
      lua_rawseti(L, -2, static_cast<int>(Index + 1));
    }
    std::uint64_t Pairs = 0;
    if (!In.Count(Pairs))
      break;
    for (std::uint64_t Index = 0; Index < Pairs; ++Index) {
      if (!DecodeLua(L, In, Options, Depth + 1, Error))
        return false;
      const int KeyType = lua_type(L, -1);
      if (KeyType != LUA_TSTRING && KeyType != LUA_TNUMBER &&
          KeyType != LUA_TBOOLEAN) {
        Error = "a table key is not a string, number or boolean";
        return false;
      }
      if (KeyType == LUA_TNUMBER && std::isnan(lua_tonumber(L, -1))) {
        Error = "a table key cannot be NaN";
        return false;
      }
      if (!DecodeLua(L, In, Options, Depth + 1, Error))
        return false;
      lua_rawset(L, -3);
    }
    return true;
  }
  case kInstance: {
    std::string_view ClassName;
    std::string_view Bytes;
    if (!In.String(ClassName) || !In.String(Bytes))
      break;
    std::optional<OwnedValue> Rebuilt;
    if (Options.DecodeInstance)
      Rebuilt = Options.DecodeInstance(ClassName, Bytes);
    if (!Rebuilt) {
      Error = "cannot deserialize an instance of " + std::string(ClassName);
      return false;
    }
    PushOwnedValue(L, *Rebuilt);
    return true;
  }
  default:
    Error = "the data has an unknown value tag";
    return false;
  }
  Error = "the data ends early";
  return false;
}

bool ReadHeader(Cursor &In, std::string &Error) {
  unsigned char First = 0;
  unsigned char Second = 0;
  unsigned char Version = 0;
  if (!In.Byte(First) || !In.Byte(Second) || First != kMagic[0] ||
      Second != kMagic[1]) {
    Error = "the data is not serialized by luna";
    return false;
  }
  if (!In.Byte(Version) || Version != kVersion) {
    Error = "the data is from another version of the format";
    return false;
  }
  return true;
}

Cursor CursorOver(std::string_view Bytes) {
  const auto *Start = reinterpret_cast<const unsigned char *>(Bytes.data());
  return Cursor{Start, Start + Bytes.size()};
}

// JSON ---------------------------------------------------------------------------

// JSON text must contain Unicode, not arbitrary bytes or surrogate encodings.
bool ValidUtf8(std::string_view Text) noexcept {
  for (std::size_t At = 0; At < Text.size();) {
    const auto Lead = static_cast<unsigned char>(Text[At]);
    if (Lead < 0x80) {
      ++At;
      continue;
    }
    const int Extra = Lead >= 0xC2 && Lead <= 0xDF ? 1
                    : Lead >= 0xE0 && Lead <= 0xEF ? 2
                    : Lead >= 0xF0 && Lead <= 0xF4 ? 3
                                                  : -1;
    if (Extra < 0 || Text.size() - At <= static_cast<std::size_t>(Extra))
      return false;
    const auto Next = static_cast<unsigned char>(Text[At + 1]);
    if ((Lead == 0xE0 && Next < 0xA0) ||
        (Lead == 0xED && Next >= 0xA0) ||
        (Lead == 0xF0 && Next < 0x90) ||
        (Lead == 0xF4 && Next >= 0x90))
      return false;
    for (int Index = 1; Index <= Extra; ++Index)
      if ((static_cast<unsigned char>(Text[At + Index]) & 0xC0) != 0x80)
        return false;
    At += static_cast<std::size_t>(Extra) + 1;
  }
  return true;
}

bool AppendJson(std::string &Out, std::string_view Text,
                const SerializeOptions &Options, std::string &Error) {
  if (Options.MaxJsonOutputBytes != 0 &&
      (Text.size() > Options.MaxJsonOutputBytes ||
       Out.size() > Options.MaxJsonOutputBytes - Text.size())) {
    Error = "JSON output exceeds its byte limit";
    return false;
  }
  Out.append(Text.data(), Text.size());
  return true;
}

bool PutJsonString(std::string &Out, std::string_view Text,
                   const SerializeOptions &Options, std::string &Error) {
  if (!AppendJson(Out, "\"", Options, Error))
    return false;
  for (const char Raw : Text) {
    const auto Character = static_cast<unsigned char>(Raw);
    switch (Character) {
    case '"':
      if (!AppendJson(Out, "\\\"", Options, Error))
        return false;
      break;
    case '\\':
      if (!AppendJson(Out, "\\\\", Options, Error))
        return false;
      break;
    case '\n':
      if (!AppendJson(Out, "\\n", Options, Error))
        return false;
      break;
    case '\r':
      if (!AppendJson(Out, "\\r", Options, Error))
        return false;
      break;
    case '\t':
      if (!AppendJson(Out, "\\t", Options, Error))
        return false;
      break;
    default:
      if (Character < 0x20) {
        char Escape[8];
        std::snprintf(Escape, sizeof(Escape), "\\u%04x", Character);
        if (!AppendJson(Out, Escape, Options, Error))
          return false;
      } else if (!AppendJson(Out, std::string_view(&Raw, 1), Options, Error)) {
        return false;
      }
    }
  }
  return AppendJson(Out, "\"", Options, Error);
}

bool NewLine(std::string &Out, bool Pretty, std::size_t Depth,
             const SerializeOptions &Options, std::string &Error) {
  if (!Pretty)
    return true;
  const std::string Indent = "\n" + std::string(Depth * 2, ' ');
  return AppendJson(Out, Indent, Options, Error);
}

bool WriteJson(const OwnedValue &Value, std::string &Out, bool Pretty,
               std::size_t Depth, const SerializeOptions &Options,
               std::string &Error) {
  if (Depth > 256) {
    Error = "tables nest too deeply for JSON";
    return false;
  }
  switch (Value.Kind()) {
  case ValueCategory::None:
  case ValueCategory::Nil:
    return AppendJson(Out, "null", Options, Error);
  case ValueCategory::Boolean:
    return AppendJson(Out, Value.AsBoolean() ? "true" : "false",
                      Options, Error);
  case ValueCategory::Number: {
    const double Number = Value.AsNumber();
    if (!std::isfinite(Number)) {
      Error = "JSON has no form for an infinite or NaN number";
      return false;
    }
    char Buffer[64];
    const bool Whole =
        Number == std::floor(Number) && std::fabs(Number) < 1e15;
    const auto Printed = std::to_chars(
        Buffer, Buffer + sizeof(Buffer), Number,
        Whole ? std::chars_format::fixed : std::chars_format::general,
        Whole ? 0 : 17);
    if (Printed.ec != std::errc{}) {
      Error = "JSON number cannot be formatted";
      return false;
    }
    return AppendJson(Out, std::string_view(Buffer, Printed.ptr - Buffer),
                      Options, Error);
  }
  case ValueCategory::String:
    if (!ValidUtf8(Value.AsString())) {
      Error = "JSON text contains invalid UTF-8";
      return false;
    }
    return PutJsonString(Out, Value.AsString(), Options, Error);
  case ValueCategory::Table: {
    const OwnedTable *Table = Value.AsTable();
    const bool HasFields =
        Table && (!Table->Fields.empty() || !Table->Keys.empty());
    if (!HasFields) {
      if (!AppendJson(Out, "[", Options, Error))
        return false;
      bool First = true;
      if (Table)
        for (const OwnedValue &Item : Table->Items) {
          if ((!First && !AppendJson(Out, ",", Options, Error)) ||
              !NewLine(Out, Pretty, Depth + 1, Options, Error))
            return false;
          First = false;
          if (!WriteJson(Item, Out, Pretty, Depth + 1, Options, Error))
            return false;
        }
      if (!First && !NewLine(Out, Pretty, Depth, Options, Error))
        return false;
      return AppendJson(Out, "]", Options, Error);
    }
    if (!AppendJson(Out, "{", Options, Error))
      return false;
    bool First = true;
    std::unordered_set<std::string> Names;
    auto Member = [&](std::string_view Key, const OwnedValue &Field) {
      if (!ValidUtf8(Key)) {
        Error = "a JSON key contains invalid UTF-8";
        return false;
      }
      if (!Names.emplace(Key).second) {
        Error = "JSON table keys collide after conversion to strings";
        return false;
      }
      if ((!First && !AppendJson(Out, ",", Options, Error)) ||
          !NewLine(Out, Pretty, Depth + 1, Options, Error) ||
          !PutJsonString(Out, Key, Options, Error) ||
          !AppendJson(Out, Pretty ? ": " : ":", Options, Error))
        return false;
      First = false;
      return WriteJson(Field, Out, Pretty, Depth + 1, Options, Error);
    };
    for (std::size_t Index = 0; Index < Table->Items.size(); ++Index)
      if (!Member(std::to_string(Index + 1), Table->Items[Index]))
        return false;
    for (const OwnedTable::Entry &Field : Table->Fields)
      if (!Member(Field.Key, Field.Value))
        return false;
    for (const OwnedTable::KeyedEntry &Field : Table->Keys) {
      const OwnedValue &Key = Field.Key;
      if (Key.IsNumber() && !std::isfinite(Key.AsNumber())) {
        Error = "JSON table keys must be finite";
        return false;
      }
      const std::string Name = Key.IsNumber() ? KeyText(Key.AsNumber())
                                             : Key.AsBoolean() ? "true"
                                                               : "false";
      if (!Member(Name, Field.Value))
        return false;
    }
    return NewLine(Out, Pretty, Depth, Options, Error) &&
           AppendJson(Out, "}", Options, Error);
  }
  default:
    Error = std::string("JSON has no form for a ") +
            (Value.Kind() == ValueCategory::Userdata ? "userdata"
             : Value.Kind() == ValueCategory::Function ? "function"
                                                       : "thread");
    return false;
  }
}

struct JsonParser {
  std::string_view Text;
  std::size_t At = 0;
  std::string Error;
  std::size_t MaxElements = 0;
  std::size_t Elements = 0;

  void Space() {
    while (At < Text.size() && (Text[At] == ' ' || Text[At] == '\t' ||
                                Text[At] == '\n' || Text[At] == '\r'))
      ++At;
  }

  bool Fail(const char *Why) {
    if (Error.empty())
      Error = std::string(Why) + " at offset " + std::to_string(At);
    return false;
  }

  bool Literal(std::string_view Word) {
    if (Text.substr(At, Word.size()) != Word)
      return Fail("unexpected text");
    At += Word.size();
    return true;
  }

  static void PutUtf8(std::string &Out, std::uint32_t Code) {
    if (Code < 0x80) {
      Out += static_cast<char>(Code);
    } else if (Code < 0x800) {
      Out += static_cast<char>(0xC0 | (Code >> 6));
      Out += static_cast<char>(0x80 | (Code & 0x3F));
    } else if (Code < 0x10000) {
      Out += static_cast<char>(0xE0 | (Code >> 12));
      Out += static_cast<char>(0x80 | ((Code >> 6) & 0x3F));
      Out += static_cast<char>(0x80 | (Code & 0x3F));
    } else {
      Out += static_cast<char>(0xF0 | (Code >> 18));
      Out += static_cast<char>(0x80 | ((Code >> 12) & 0x3F));
      Out += static_cast<char>(0x80 | ((Code >> 6) & 0x3F));
      Out += static_cast<char>(0x80 | (Code & 0x3F));
    }
  }

  bool Hex4(std::uint32_t &Out) {
    if (Text.size() - At < 4)
      return Fail("a \\u escape is cut short");
    Out = 0;
    for (int Digit = 0; Digit < 4; ++Digit) {
      const char Character = Text[At++];
      Out <<= 4;
      if (Character >= '0' && Character <= '9')
        Out |= static_cast<std::uint32_t>(Character - '0');
      else if (Character >= 'a' && Character <= 'f')
        Out |= static_cast<std::uint32_t>(Character - 'a' + 10);
      else if (Character >= 'A' && Character <= 'F')
        Out |= static_cast<std::uint32_t>(Character - 'A' + 10);
      else
        return Fail("a \\u escape has a bad digit");
    }
    return true;
  }

  bool String(std::string &Out) {
    ++At; // the opening quote
    while (At < Text.size()) {
      const char Character = Text[At++];
      if (Character == '"')
        return ValidUtf8(Out) || Fail("a string contains invalid UTF-8");
      if (static_cast<unsigned char>(Character) < 0x20)
        return Fail("a string holds a control character");
      if (Character != '\\') {
        Out += Character;
        continue;
      }
      if (At >= Text.size())
        break;
      const char Escape = Text[At++];
      switch (Escape) {
      case '"':
      case '\\':
      case '/':
        Out += Escape;
        break;
      case 'b':
        Out += '\b';
        break;
      case 'f':
        Out += '\f';
        break;
      case 'n':
        Out += '\n';
        break;
      case 'r':
        Out += '\r';
        break;
      case 't':
        Out += '\t';
        break;
      case 'u': {
        std::uint32_t Code = 0;
        if (!Hex4(Code))
          return false;
        if (Code >= 0xD800 && Code <= 0xDBFF) {
          if (Text.substr(At, 2) != "\\u")
            return Fail("a high surrogate needs a low surrogate");
          At += 2;
          std::uint32_t Low = 0;
          if (!Hex4(Low))
            return false;
          if (Low < 0xDC00 || Low > 0xDFFF)
            return Fail("a high surrogate needs a low surrogate");
          Code = 0x10000 + ((Code - 0xD800) << 10) + (Low - 0xDC00);
        } else if (Code >= 0xDC00 && Code <= 0xDFFF) {
          return Fail("a low surrogate has no high surrogate");
        }
        PutUtf8(Out, Code);
        break;
      }
      default:
        return Fail("a string has an unknown escape");
      }
    }
    return Fail("a string is not closed");
  }

  bool Value(OwnedValue &Out, std::size_t Depth) {
    if (MaxElements != 0 && ++Elements > MaxElements)
      return Fail("JSON contains too many elements");
    if (Depth > 256)
      return Fail("JSON nests too deeply");
    Space();
    if (At >= Text.size())
      return Fail("a value is missing");
    const char Character = Text[At];
    if (Character == '{') {
      ++At;
      OwnedTable Table;
      Table.Fields.reserve(8);
      std::unordered_map<std::string, std::size_t> Fields;
      Space();
      if (At < Text.size() && Text[At] == '}') {
        ++At;
        Out = OwnedValue::FromTable(std::move(Table));
        return true;
      }
      for (;;) {
        Space();
        if (At >= Text.size() || Text[At] != '"')
          return Fail("an object key must be a string");
        std::string Key;
        if (!String(Key))
          return false;
        Space();
        if (At >= Text.size() || Text[At] != ':')
          return Fail("a ':' is missing");
        ++At;
        OwnedValue Field;
        if (!Value(Field, Depth + 1))
          return false;
        if (Field.Kind() != ValueCategory::Nil &&
            Field.Kind() != ValueCategory::None) {
          const auto [Found, Added] =
              Fields.emplace(Key, Table.Fields.size());
          if (Added)
            Table.Fields.push_back({std::move(Key), std::move(Field)});
          else
            Table.Fields[Found->second].Value = std::move(Field);
        }
        Space();
        if (At < Text.size() && Text[At] == ',') {
          ++At;
          continue;
        }
        if (At < Text.size() && Text[At] == '}') {
          ++At;
          Out = OwnedValue::FromTable(std::move(Table));
          return true;
        }
        return Fail("a ',' or '}' is missing");
      }
    }
    if (Character == '[') {
      ++At;
      OwnedTable Table;
      Table.Items.reserve(8);
      Space();
      if (At < Text.size() && Text[At] == ']') {
        ++At;
        Out = OwnedValue::FromTable(std::move(Table));
        return true;
      }
      for (;;) {
        OwnedValue Item;
        if (!Value(Item, Depth + 1))
          return false;
        Table.Items.push_back(std::move(Item));
        Space();
        if (At < Text.size() && Text[At] == ',') {
          ++At;
          continue;
        }
        if (At < Text.size() && Text[At] == ']') {
          ++At;
          Out = OwnedValue::FromTable(std::move(Table));
          return true;
        }
        return Fail("a ',' or ']' is missing");
      }
    }
    if (Character == '"') {
      std::string Piece;
      if (!String(Piece))
        return false;
      Out = OwnedValue::Text(Piece);
      return true;
    }
    if (Character == 't') {
      Out = OwnedValue::Boolean(true);
      return Literal("true");
    }
    if (Character == 'f') {
      Out = OwnedValue::Boolean(false);
      return Literal("false");
    }
    if (Character == 'n') {
      Out = OwnedValue();
      return Literal("null");
    }
    const std::size_t Start = At;
    if (Text[At] == '-')
      ++At;
    if (At >= Text.size())
      return Fail("a number is malformed");
    if (Text[At] == '0') {
      ++At;
      if (At < Text.size() && Text[At] >= '0' && Text[At] <= '9')
        return Fail("a number has a leading zero");
    } else if (Text[At] >= '1' && Text[At] <= '9') {
      while (At < Text.size() && Text[At] >= '0' && Text[At] <= '9')
        ++At;
    } else {
      return Fail("unexpected text");
    }
    if (At < Text.size() && Text[At] == '.') {
      ++At;
      if (At >= Text.size() || Text[At] < '0' || Text[At] > '9')
        return Fail("a number has no fractional digits");
      while (At < Text.size() && Text[At] >= '0' && Text[At] <= '9')
        ++At;
    }
    if (At < Text.size() && (Text[At] == 'e' || Text[At] == 'E')) {
      ++At;
      if (At < Text.size() && (Text[At] == '+' || Text[At] == '-'))
        ++At;
      if (At >= Text.size() || Text[At] < '0' || Text[At] > '9')
        return Fail("a number has no exponent digits");
      while (At < Text.size() && Text[At] >= '0' && Text[At] <= '9')
        ++At;
    }
    const char *First = Text.data() + Start;
    const char *Last = Text.data() + At;
    double Parsed = 0.0;
#if defined(_LIBCPP_VERSION)
    std::istringstream Input{std::string(First, Last)};
    Input.imbue(std::locale::classic());
    Input >> std::noskipws >> Parsed;
    if (!Input || Input.peek() != std::char_traits<char>::eof() ||
        !std::isfinite(Parsed))
      return Fail("a number is malformed or out of range");
#else
    const auto Read = std::from_chars(First, Last, Parsed,
                                    std::chars_format::general);
    if (Read.ec != std::errc{} || Read.ptr != Last ||
        !std::isfinite(Parsed))
      return Fail("a number is malformed or out of range");
#endif
    Out = OwnedValue::Number(Parsed);
    return true;
  }
};

// A Luau value read for JSON: like reading into an OwnedValue, but a table
// that contains itself is an error rather than cut off.
bool ReadForJson(lua_State *L, int Index, OwnedValue &Out,
                 std::vector<const void *> &Path, std::string &Error) {
  if (lua_type(L, Index) != LUA_TTABLE) {
    Out = ArgumentPack(static_cast<void *>(L), Index, 1).At(0);
    return true;
  }
  const void *Identity = lua_topointer(L, Index);
  if (std::find(Path.begin(), Path.end(), Identity) != Path.end()) {
    Error = "cannot write a table that contains itself as JSON";
    return false;
  }
  if (Path.size() > 256 || !lua_checkstack(L, 4)) {
    Error = "tables nest too deeply for JSON";
    return false;
  }
  const int Table = Index < 0 ? lua_gettop(L) + Index + 1 : Index;
  Path.push_back(Identity);
  OwnedTable Result;
  const int Length = static_cast<int>(lua_objlen(L, Table));
  Result.Items.reserve(static_cast<std::size_t>(Length));
  for (int Position = 1; Position <= Length; ++Position) {
    lua_rawgeti(L, Table, Position);
    OwnedValue Item;
    const bool Ok = ReadForJson(L, lua_gettop(L), Item, Path, Error);
    lua_pop(L, 1);
    if (!Ok)
      return false;
    Result.Items.push_back(std::move(Item));
  }
  lua_pushnil(L);
  while (lua_next(L, Table) != 0) {
    std::string Name;
    OwnedValue Key;
    bool Keep = true;
    const int Kind = lua_type(L, -2);
    if (Kind == LUA_TSTRING) {
      std::size_t KeyLength = 0;
      const char *Text = lua_tolstring(L, -2, &KeyLength);
      Name.assign(Text, KeyLength);
    } else if (Kind == LUA_TNUMBER) {
      const double Number = lua_tonumber(L, -2);
      Keep = !(Number >= 1.0 && Number <= Length && std::floor(Number) == Number);
      Key = OwnedValue::Number(Number);
    } else if (Kind == LUA_TBOOLEAN) {
      Key = OwnedValue::Boolean(lua_toboolean(L, -2) != 0);
    } else {
      lua_pop(L, 2);
      Error = "a JSON object key must be a string, number or boolean";
      return false;
    }
    if (Keep) {
      OwnedValue Field;
      if (!ReadForJson(L, lua_gettop(L), Field, Path, Error)) {
        lua_pop(L, 2);
        return false;
      }
      if (Kind == LUA_TSTRING)
        Result.Fields.push_back({std::move(Name), std::move(Field)});
      else
        Result.Keys.push_back({std::move(Key), std::move(Field)});
    }
    lua_pop(L, 1);
  }
  Path.pop_back();
  Out = OwnedValue::FromTable(std::move(Result));
  return true;
}

// What serialize.decode returns: the bytes, decoded straight onto the stack.
struct Decoded {
  std::string Bytes;
  std::shared_ptr<const SerializeOptions> Options;
};
} // namespace

template <> struct CustomCodec<Decoded, void> {
  static constexpr bool Enabled = true;
  static bool Read(lua_State *, int, Decoded &, ArgError &Error) {
    Error.Set("not a parameter type");
    return false;
  }
  static bool Accepts(lua_State *, int) { return false; }
  static int Write(lua_State *L, const Decoded &Value) {
    if (Value.Options->MaxDecodeBytes != 0 &&
        Value.Bytes.size() > Value.Options->MaxDecodeBytes)
      throw MarshalError("the data exceeds the decode byte limit");
    Cursor In = CursorOver(Value.Bytes);
    std::string Error;
    const int Base = lua_gettop(L);
    if (!ReadHeader(In, Error) ||
        !DecodeLua(L, In, *Value.Options, 0, Error)) {
      lua_settop(L, Base);
      throw MarshalError(Error);
    }
    if (In.At != In.End) {
      lua_settop(L, Base);
      throw MarshalError("the data has bytes after its value");
    }
    return 1;
  }
  static void Describe(std::string &Out) { Out += "any"; }
};
} // namespace detail

Outcome<std::string> Serialize(const OwnedValue &Value,
                               const SerializeOptions &Options) {
  std::string Out(detail::kMagic, 2);
  Out += static_cast<char>(detail::kVersion);
  std::string Error;
  if (!detail::Room(Out, 0, Options, Error) ||
      !detail::EncodeOwned(Value, Out, Options, 0, Error))
    return Outcome<std::string>(
        ErrorDiagnostic(ErrorCategory::Runtime, std::move(Error)));
  return Outcome<std::string>(std::move(Out));
}

Outcome<OwnedValue> Deserialize(std::string_view Bytes,
                                const SerializeOptions &Options) {
  if (Options.MaxDecodeBytes != 0 && Bytes.size() > Options.MaxDecodeBytes)
    return Outcome<OwnedValue>(ErrorDiagnostic(
        ErrorCategory::Runtime, "the data exceeds the decode byte limit"));
  detail::Cursor In = detail::CursorOver(Bytes);
  std::string Error;
  OwnedValue Value;
  try {
    if (detail::ReadHeader(In, Error) &&
        detail::DecodeOwned(In, Value, Options, 0, Error) && In.At != In.End)
      Error = "the data has bytes after its value";
  } catch (const std::exception &Thrown) {
    Error = Thrown.what();
  }
  if (!Error.empty())
    return Outcome<OwnedValue>(
        ErrorDiagnostic(ErrorCategory::Runtime, std::move(Error)));
  return Outcome<OwnedValue>(std::move(Value));
}

Outcome<std::string> ToJson(const OwnedValue &Value, bool Pretty,
                            const SerializeOptions &Options) {
  std::string Out;
  std::string Error;
  if (!detail::WriteJson(Value, Out, Pretty, 0, Options, Error))
    return Outcome<std::string>(
        ErrorDiagnostic(ErrorCategory::Runtime, std::move(Error)));
  return Outcome<std::string>(std::move(Out));
}

Outcome<OwnedValue> FromJson(std::string_view Text,
                             const SerializeOptions &Options) {
  if (Options.MaxJsonBytes != 0 && Text.size() > Options.MaxJsonBytes)
    return Outcome<OwnedValue>(ErrorDiagnostic(
        ErrorCategory::Runtime, "JSON exceeds its byte limit"));
  detail::JsonParser Parser{Text};
  Parser.MaxElements = Options.MaxJsonElements;
  OwnedValue Value;
  if (Parser.Value(Value, 0)) {
    Parser.Space();
    if (Parser.At != Text.size())
      Parser.Fail("there is text after the value");
  }
  if (!Parser.Error.empty())
    return Outcome<OwnedValue>(
        ErrorDiagnostic(ErrorCategory::Runtime, std::move(Parser.Error)));
  return Outcome<OwnedValue>(std::move(Value));
}

RegistrationResult RegisterSerialization(BindingRegistry Registry,
                                         SerializeOptions Options) {
  auto Shared = std::make_shared<const SerializeOptions>(std::move(Options));
  NamespaceBuilder Library = Registry.RegisterNamespace("serialize");
  Library
      .RegisterFunction("encode",
                        [Shared](ArgumentPack Rest) {
                          auto *L = static_cast<lua_State *>(Rest.GetVM());
                          if (Rest.Empty())
                            throw std::runtime_error("a value to encode is missing");
                          std::string Out(detail::kMagic, 2);
                          Out += static_cast<char>(detail::kVersion);
                          std::vector<const void *> Path;
                          std::string Error;
                          if (!detail::Room(Out, 0, *Shared, Error) ||
                              !detail::EncodeLua(L, 1, Out, *Shared, Path,
                                                 Error))
                            throw std::runtime_error(Error);
                          return Out;
                        })
      .RegisterFunction("decode",
                        [Shared](std::string Bytes) {
                          return detail::Decoded{std::move(Bytes), Shared};
                        })
      .RegisterFunction("tojson",
                        [Shared](ArgumentPack Rest) {
                          auto *L = static_cast<lua_State *>(Rest.GetVM());
                          if (Rest.Empty())
                            throw std::runtime_error("a value to write is missing");
                          const bool Pretty = lua_toboolean(L, 2) != 0;
                          OwnedValue Read;
                          std::vector<const void *> Path;
                          std::string Error;
                          if (!detail::ReadForJson(L, 1, Read, Path, Error))
                            throw std::runtime_error(Error);
                          Outcome<std::string> Text =
                              ToJson(Read, Pretty, *Shared);
                          if (!Text)
                            throw std::runtime_error(Text.Message());
                          return std::move(Text).Value();
                        })
      .RegisterFunction("fromjson", [Shared](std::string Text) {
        Outcome<OwnedValue> Value = FromJson(Text, *Shared);
        if (!Value)
          throw std::runtime_error(Value.Message());
        return std::move(Value).Value();
      });
  return Library.Commit();
}
} // namespace luna
