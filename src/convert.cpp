#include "runtime.hpp"

#include <luna/convert.hpp>
#include <luna/value.hpp>

#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace luna {
namespace detail {
namespace {
// Tables nest, and a cycle is bounded by this rather than followed.
constexpr int kMaxDepth = 32;

struct ReadContext {
  std::unordered_map<const void *, OwnedValue> Ready;
  std::unordered_set<const void *> Visiting;
  std::size_t Bytes = 0;
  std::size_t Values = 0;
  std::size_t MaxBytes = 64u << 20;
  std::size_t MaxValues = 65536;
  bool Strict = false;

  explicit ReadContext(lua_State *L) {
    if (const Runtime *R = RuntimeFromLua(L)) {
      MaxBytes = R->Settings.MaxConversionBytes;
      MaxValues = R->Settings.MaxConversionValues;
      Strict = R->Settings.StrictValueConversion;
    }
  }

  void ChargeBytes(std::size_t Size) {
    if (MaxBytes != 0 && (Size > MaxBytes || Bytes > MaxBytes - Size))
      throw MarshalError("the value exceeds the host conversion byte limit");
    Bytes += Size;
  }

  void ChargeValue() {
    if (MaxValues != 0 && Values >= MaxValues)
      throw MarshalError("the value exceeds the host conversion element limit");
    ++Values;
    ChargeBytes(sizeof(OwnedValue));
  }
};

OwnedValue ReadOwnedInner(lua_State *L, int Index, int Depth,
                          ReadContext &Context) {
  Context.ChargeValue();
  switch (lua_type(L, Index)) {
  case LUA_TNIL:
    return OwnedValue();

  case LUA_TBOOLEAN:
    return OwnedValue::Boolean(lua_toboolean(L, Index) != 0);

  case LUA_TNUMBER:
    return OwnedValue::Number(lua_tonumber(L, Index));

  case LUA_TSTRING: {
    std::size_t Length = 0;
    const char *Text = lua_tolstring(L, Index, &Length);
    Context.ChargeBytes(Length);
    return OwnedValue::Text(std::string_view(Text, Length));
  }

  case LUA_TUSERDATA: {
    // Described as it was when read. Only an object the host shares is kept
    // alive, because only that one can go back into Lua.
    Object *Instance = CheckedObject(L, Index);
    if (!Instance)
      return OwnedValue::FromOpaque(ValueCategory::Userdata);

    Model *World = ModelFromLua(L);
    const ClassInfo *Info = World ? World->Class(Instance->ClassId) : nullptr;
    OwnedValue::InstanceRef Described;
    Described.Live = IsObjectUsable(Instance);
    Described.Pointer = Instance->Pointer;
    if (Info) {
      Described.ClassName = Info->Name;
      Described.TypeToken = Info->Token;
    }
    if (Described.Live && luaL_callmeta(L, Index, "__tostring")) {
      if (const char *Text = lua_tostring(L, -1))
        Described.Text = Text;
      lua_pop(L, 1);
    }
    if (Described.Live && Info &&
        static_cast<ObjectTag>(Instance->Tag) == ObjectTag::Shared &&
        Instance->Shared)
      Described.Object = Instance->Shared;
    Context.ChargeBytes(Described.ClassName.size() + Described.Text.size());
    return OwnedValue::FromUserdata(std::move(Described));
  }

  case LUA_TFUNCTION:
    return OwnedValue::FromOpaque(ValueCategory::Function);

  case LUA_TTHREAD:
    return OwnedValue::FromOpaque(ValueCategory::Thread);

  case LUA_TTABLE: {
    if (Depth >= kMaxDepth) {
      if (Context.Strict)
        throw MarshalError("a table exceeds the value conversion depth limit");
      return OwnedValue::Table();
    }
    if (!lua_checkstack(L, 3))
      throw MarshalError("the Lua stack is full during value conversion");

    const int Absolute = Index < 0 && Index > LUA_REGISTRYINDEX
                             ? lua_gettop(L) + Index + 1
                             : Index;
    const void *Identity = lua_topointer(L, Absolute);
    if (const auto Found = Context.Ready.find(Identity);
        Found != Context.Ready.end())
      return Found->second;
    if (!Context.Visiting.insert(Identity).second) {
      if (Context.Strict)
        throw MarshalError("a table contains a reference cycle");
      return OwnedValue::Table();
    }

    Context.ChargeBytes(sizeof(OwnedTable));
    OwnedTable Table;
    // The sequence keeps its positions, holes included.
    const int Length = static_cast<int>(lua_objlen(L, Absolute));
    if (Context.MaxValues != 0 &&
        static_cast<std::size_t>(Length) >
            Context.MaxValues - std::min(Context.Values, Context.MaxValues))
      throw MarshalError("the value exceeds the host conversion element limit");
    Table.Items.reserve(static_cast<std::size_t>(Length));
    for (int Position = 1; Position <= Length; ++Position) {
      lua_rawgeti(L, Absolute, Position);
      Table.Items.push_back(
          ReadOwnedInner(L, lua_gettop(L), Depth + 1, Context));
      lua_pop(L, 1);
    }

    // Everything else keeps its original string, numeric or boolean key.
    lua_pushnil(L);
    while (lua_next(L, Absolute) != 0) {
      const int ValueIndex = lua_gettop(L);
      const int KeyIndex = ValueIndex - 1;
      if (lua_type(L, KeyIndex) == LUA_TSTRING) {
        std::size_t KeyLength = 0;
        const char *Text = lua_tolstring(L, KeyIndex, &KeyLength);
        Context.ChargeBytes(KeyLength + sizeof(OwnedTable::Entry));
        Table.Fields.push_back(
            OwnedTable::Entry{std::string(Text, KeyLength),
                              ReadOwnedInner(L, ValueIndex, Depth + 1, Context)});
      } else if (lua_type(L, KeyIndex) == LUA_TNUMBER) {
        const double Key = lua_tonumber(L, KeyIndex);
        const bool InSequence =
            Key >= 1.0 && Key <= Length && std::floor(Key) == Key;
        if (!InSequence)
          Table.Keys.push_back(
              OwnedTable::KeyedEntry{OwnedValue::Number(Key),
                                     ReadOwnedInner(L, ValueIndex, Depth + 1,
                                                    Context)});
      } else if (lua_type(L, KeyIndex) == LUA_TBOOLEAN) {
        Table.Keys.push_back(
            OwnedTable::KeyedEntry{
                OwnedValue::Boolean(lua_toboolean(L, KeyIndex) != 0),
                ReadOwnedInner(L, ValueIndex, Depth + 1, Context)});
      } else {
        throw MarshalError("a table key is not a string, number or boolean");
      }

      lua_pop(L, 1);
    }
    Context.Visiting.erase(Identity);
    OwnedValue Result = OwnedValue::FromTable(std::move(Table));
    Context.Ready.emplace(Identity, Result);
    return Result;
  }

  default:
    return OwnedValue();
  }
}

OwnedValue ReadOwned(lua_State *L, int Index, int Depth) {
  ReadContext Context(L);
  return ReadOwnedInner(L, Index, Depth, Context);
}
} // namespace
} // namespace detail

OwnedValue OwnedValue::Table() {
  OwnedValue Result;
  auto Table = std::make_shared<OwnedTable>();
  Table->Fields.reserve(16);
  Table->Items.reserve(8);
  Result.Data = std::move(Table);
  return Result;
}

OwnedValue OwnedValue::FromTable(OwnedTable Table) {
  OwnedValue Result;
  Result.Data = std::make_shared<OwnedTable>(std::move(Table));
  return Result;
}

OwnedValue &OwnedValue::SetField(std::string_view Name, OwnedValue FieldValue) {
  auto *Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  if (!Slot) {
    Data = std::make_shared<OwnedTable>();
    Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  }

  if (Slot->use_count() > 1)
    *Slot = std::make_shared<OwnedTable>(**Slot);

  for (OwnedTable::Entry &Entry : (*Slot)->Fields) {
    if (Entry.Key == Name) {
      Entry.Value = std::move(FieldValue);
      return *this;
    }
  }
  (*Slot)->Fields.push_back(
      OwnedTable::Entry{std::string(Name), std::move(FieldValue)});
  return *this;
}

OwnedValue &OwnedValue::SetKey(OwnedValue Key, OwnedValue FieldValue) {
  if ((!Key.IsNumber() && !Key.IsBoolean()) ||
      (Key.IsNumber() && std::isnan(Key.AsNumber())))
    throw std::invalid_argument("table keys must be numbers or booleans");
  auto *Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  if (!Slot) {
    Data = std::make_shared<OwnedTable>();
    Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  }
  if (Slot->use_count() > 1)
    *Slot = std::make_shared<OwnedTable>(**Slot);

  for (OwnedTable::KeyedEntry &Entry : (*Slot)->Keys) {
    const bool Match =
        Key.IsNumber() ? Entry.Key.IsNumber() &&
                             Entry.Key.AsNumber() == Key.AsNumber()
                       : Entry.Key.IsBoolean() &&
                             Entry.Key.AsBoolean() == Key.AsBoolean();
    if (Match) {
      Entry.Value = std::move(FieldValue);
      return *this;
    }
  }
  (*Slot)->Keys.push_back(
      OwnedTable::KeyedEntry{std::move(Key), std::move(FieldValue)});
  return *this;
}

OwnedValue &OwnedValue::Append(OwnedValue Item) {
  auto *Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  if (!Slot) {
    Data = std::make_shared<OwnedTable>();
    Slot = std::get_if<std::shared_ptr<OwnedTable>>(&Data);
  } else if (Slot->use_count() > 1) {
    *Slot = std::make_shared<OwnedTable>(**Slot);
  }

  (*Slot)->Items.push_back(std::move(Item));
  return *this;
}

namespace detail {
namespace {
int PushOwnedInner(lua_State *L, const OwnedValue &Value, int Depth,
                   ReadContext &Context) {
  Context.ChargeValue();
  if (const auto *Instance = Value.AsInstance()) {
    // A userdata the host does not share has no way back into Lua.
    if (!Instance->Object || !Instance->TypeToken) {
      lua_pushnil(L);
      return 1;
    }
    // Shares the object with the VM, so the userdata cannot outlive its owner.
    if (PushSharedInstance(L, Instance->TypeToken, Instance->Object))
      return 1;
    throw MarshalError("an instance of a class that is not registered cannot "
                       "be passed to Lua");
  }

  if (const OwnedTable *Table = Value.AsTable()) {
    if (Depth >= 64)
      throw MarshalError("tables nest too deeply for value conversion");
    if (!lua_checkstack(L, 4))
      throw MarshalError("the Lua stack is full during value conversion");
    if (Table->Fields.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        Table->Items.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
      throw MarshalError("the converted table is too large");
    Context.ChargeBytes(sizeof(OwnedTable));
    const int FieldCount = static_cast<int>(Table->Fields.size());
    const int ItemCount = static_cast<int>(Table->Items.size());
    lua_createtable(L, ItemCount, FieldCount);
    // The table is new and has no metatable, so a raw write is the same as
    // lua_setfield without the strlen and the metamethod lookup.
    for (const OwnedTable::KeyedEntry &Field : Table->Keys) {
      PushOwnedInner(L, Field.Key, Depth + 1, Context);
      PushOwnedInner(L, Field.Value, Depth + 1, Context);
      lua_rawset(L, -3);
    }
    for (const OwnedTable::Entry &Field : Table->Fields) {
      Context.ChargeBytes(Field.Key.size() + sizeof(OwnedTable::Entry));
      lua_pushlstring(L, Field.Key.data(), Field.Key.size());
      PushOwnedInner(L, Field.Value, Depth + 1, Context);
      lua_rawset(L, -3);
    }

    int Position = 1;
    for (const OwnedValue &Item : Table->Items) {
      PushOwnedInner(L, Item, Depth + 1, Context);
      lua_rawseti(L, -2, Position++);
    }
    return 1;
  }

  if (std::holds_alternative<std::monostate>(Value.Get())) {
    lua_pushnil(L);
    return 1;
  }
  if (Value.IsBoolean()) {
    lua_pushboolean(L, Value.AsBoolean() ? 1 : 0);
    return 1;
  }
  if (Value.IsNumber()) {
    lua_pushnumber(L, Value.AsNumber());
    return 1;
  }
  if (Value.IsString()) {
    const std::string_view Text = Value.AsString();
    Context.ChargeBytes(Text.size());
    lua_pushlstring(L, Text.data(), Text.size());
    return 1;
  }

  lua_pushnil(L);
  return 1;
}
} // namespace

int PushOwnedValue(lua_State *L, const OwnedValue &Value) {
  ReadContext Context(L);
  return PushOwnedInner(L, Value, 0, Context);
}

int PushValuePack(lua_State *L, const ValuePack &Pack) {
  ReadContext Context(L);
  int Pushed = 0;
  for (const OwnedValue &Value : Pack.Values())
    Pushed += PushOwnedInner(L, Value, 0, Context);
  return Pushed;
}
} // namespace detail

OwnedValue ArgumentPack::At(std::size_t Index) const {
  if (!VM_ || Index >= Size())
    return OwnedValue();

  auto *L = static_cast<lua_State *>(VM_);
  const int Top = lua_gettop(L);
  try {
    return detail::ReadOwned(L, First_ + static_cast<int>(Index), 0);
  } catch (...) {
    lua_settop(L, Top);
    throw;
  }
}

Value ArgumentPack::View(std::size_t Index) const {
  Value Result;
  if (!VM_ || Index >= Size())
    return Result;

  auto *L = static_cast<lua_State *>(VM_);
  const int Absolute = First_ + static_cast<int>(Index);
  switch (lua_type(L, Absolute)) {
  case LUA_TNIL:
    Result.Kind = ValueCategory::Nil;
    break;
  case LUA_TBOOLEAN:
    Result.Kind = ValueCategory::Boolean;
    Result.Flag = lua_toboolean(L, Absolute) != 0;
    break;
  case LUA_TNUMBER:
    Result.Kind = ValueCategory::Number;
    Result.Number_ = lua_tonumber(L, Absolute);
    break;
  case LUA_TSTRING: {
    std::size_t Length = 0;
    const char *Text = lua_tolstring(L, Absolute, &Length);
    Result.Kind = ValueCategory::String;
    Result.Text = std::string_view(Text, Length);
    break;
  }
  case LUA_TTABLE:
    Result.Kind = ValueCategory::Table;
    break;
  case LUA_TFUNCTION:
    Result.Kind = ValueCategory::Function;
    break;
  case LUA_TUSERDATA:
    Result.Kind = ValueCategory::Userdata;
    break;
  case LUA_TTHREAD:
    Result.Kind = ValueCategory::Thread;
    break;
  default:
    break;
  }
  return Result;
}

namespace detail {
bool SetTableField(lua_State *L, int TableIndex, const char *Name) {
  const int Absolute =
      TableIndex < 0 ? lua_gettop(L) + TableIndex + 1 : TableIndex;
  if (!lua_istable(L, Absolute) || !Name)
    return false;
  lua_setfield(L, Absolute, Name);
  return true;
}
} // namespace detail
} // namespace luna

namespace luna {
std::optional<std::string> OwnedValue::ToText() const {
  if (IsString())
    return std::string(AsString());
  if (IsBoolean())
    return std::string(AsBoolean() ? "true" : "false");
  if (IsNumber()) {
    char Buffer[64];
    const auto Printed =
        std::to_chars(Buffer, Buffer + sizeof(Buffer), AsNumber(),
                      std::chars_format::general, 14);
    if (Printed.ec == std::errc{})
      return std::string(Buffer, Printed.ptr);
    return std::nullopt;
  }
  return std::nullopt;
}

std::size_t OwnedValue::Size() const noexcept {
  const OwnedTable *Table = AsTable();
  return Table ? Table->Items.size() : 0;
}

std::size_t OwnedValue::FieldCount() const noexcept {
  const OwnedTable *Table = AsTable();
  return Table ? Table->Fields.size() : 0;
}

std::size_t OwnedValue::KeyCount() const noexcept {
  const OwnedTable *Table = AsTable();
  return Table ? Table->Keys.size() : 0;
}

const OwnedValue &OwnedValue::KeyAt(std::size_t Index) const noexcept {
  static const OwnedValue Nil;
  const OwnedTable *Table = AsTable();
  return Table && Index < Table->Keys.size() ? Table->Keys[Index].Key : Nil;
}

const OwnedValue &OwnedValue::KeyValue(std::size_t Index) const noexcept {
  static const OwnedValue Nil;
  const OwnedTable *Table = AsTable();
  return Table && Index < Table->Keys.size() ? Table->Keys[Index].Value : Nil;
}

const OwnedValue &OwnedValue::Element(std::size_t Index) const noexcept {
  static const OwnedValue Nil;
  const OwnedTable *Table = AsTable();
  return Table && Index < Table->Items.size() ? Table->Items[Index] : Nil;
}

std::string_view OwnedValue::FieldName(std::size_t Index) const noexcept {
  const OwnedTable *Table = AsTable();
  return Table && Index < Table->Fields.size()
             ? std::string_view(Table->Fields[Index].Key)
             : std::string_view();
}

const OwnedValue &OwnedValue::Field(std::string_view Name) const noexcept {
  static const OwnedValue Nil;
  if (const OwnedTable *Table = AsTable()) {
    for (const OwnedTable::Entry &Entry : Table->Fields) {
      if (Entry.Key == Name)
        return Entry.Value;
    }
  }
  return Nil;
}
} // namespace luna
