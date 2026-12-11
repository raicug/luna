#include "runtime.hpp"

#include <luna/convert.hpp>

#include <lua.h>
#include <lualib.h>

#include <memory>
#include <new>
#include <string>
#include <utility>

namespace luna {
namespace detail {
namespace {
void DestroyObject(void *Memory) {
  auto *Instance = static_cast<Object *>(Memory);
  if (!Instance || Instance->Magic != kObjectMagic)
    return;

  Instance->Magic = 0;
  if (static_cast<ObjectTag>(Instance->Tag) == ObjectTag::Owned &&
      Instance->Destroy)
    Instance->Destroy(Instance->Pointer);
  // Releases the shared holder, if any; the other members are trivial.
  Instance->~Object();
}

// The caller already resolved the class, so the model is not consulted again.
Object *NewObject(lua_State *L, const ClassInfo &Info, ObjectTag Tag) {
  if (Info.Tagged) {
    // The VM attaches the class metatable and the destructor from the tag.
    void *Memory = lua_newuserdatataggedwithmetatable(
        L, sizeof(Object), static_cast<int>(Info.Id));
    auto *Instance = new (Memory) Object{};
    Instance->Magic = kObjectMagic;
    Instance->ClassId = Info.Id;
    Instance->Tag = static_cast<std::uint8_t>(Tag);
    return Instance;
  }

  void *Memory = lua_newuserdatadtor(L, sizeof(Object), &DestroyObject);
  auto *Instance = new (Memory) Object{};
  Instance->Magic = kObjectMagic;
  Instance->ClassId = Info.Id;
  Instance->Tag = static_cast<std::uint8_t>(Tag);
  if (Info.MetatableRef != LUA_NOREF) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, Info.MetatableRef);
    lua_setmetatable(L, -2);
  }
  return Instance;
}

// The class registered for a type token, or null.
const ClassInfo *ClassForToken(lua_State *L, const void *TypeToken) {
  Model *World = ModelFromLua(L);
  return World ? World->Class(World->ClassIdForToken(TypeToken)) : nullptr;
}

const char *NameOfClass(lua_State *L, TypeId ClassId) {
  Model *World = ModelFromLua(L);
  const ClassInfo *Info = World ? World->Class(ClassId) : nullptr;
  return Info ? Info->Name.c_str() : "instance";
}

bool IsUsable(const Object *Instance) {
  if (static_cast<ObjectTag>(Instance->Tag) != ObjectTag::Borrowed ||
      !Instance->Control)
    return true;
  auto *Control = static_cast<LifetimeHandle::Control *>(Instance->Control);
  return Control->Alive.load(std::memory_order_acquire);
}
} // namespace

void DestroyTaggedObject(lua_State *, void *Memory) {
  DestroyObject(Memory);
}

bool IsObjectUsable(const Object *Instance) noexcept {
  return Instance && IsUsable(Instance);
}

Object *CheckedObject(lua_State *L, int Index) noexcept {
  if (lua_type(L, Index) != LUA_TUSERDATA)
    return nullptr;
  const int Tag = lua_userdatatag(L, Index);
  const int Size = lua_objlen(L, Index);
  if (Tag == LUA_UTAG_LIMIT
          ? Size != static_cast<int>(sizeof(Object) + sizeof(lua_Destructor))
          : Size != static_cast<int>(sizeof(Object)))
    return nullptr;
  auto *Instance = static_cast<Object *>(lua_touserdata(L, Index));
  if (!Instance || Instance->Magic != kObjectMagic)
    return nullptr;
  Model *World = ModelFromLua(L);
  const ClassInfo *Info = World ? World->Class(Instance->ClassId) : nullptr;
  if (!Info || (Info->Tagged ? Tag != static_cast<int>(Info->Id)
                            : Tag != LUA_UTAG_LIMIT))
    return nullptr;
  return Instance;
}

std::shared_ptr<Liveness> LivenessOf(void *VM) noexcept {
  Runtime *R = RuntimeFromLua(static_cast<lua_State *>(VM));
  return R ? R->Token : nullptr;
}

TypeId ClassIdForToken(lua_State *L, const void *Token) noexcept {
  Model *World = ModelFromLua(L);
  if (!World || !Token)
    return NoType;
  return World->ClassIdForToken(Token);
}

bool ReadUserdataPointer(lua_State *L, int Index, TypeId ClassId, void **Out,
                         std::string &Why) {
  if (lua_type(L, Index) != LUA_TUSERDATA) {
    Why = "expected ";
    Why += ClassId == NoType ? "an instance" : NameOfClass(L, ClassId);
    Why += ", got ";
    Why += LuaTypeName(L, Index);
    return false;
  }

  Object *Instance = CheckedObject(L, Index);
  if (!Instance) {
    Why = "expected an instance, got a foreign userdata";
    return false;
  }

  if (!IsUsable(Instance)) {
    Why = "the instance is no longer available";
    return false;
  }

  if (ClassId == NoType) {
    Why = "the expected class is not registered";
    return false;
  }

  if (Instance->ClassId != ClassId) {
    Why = "expected ";
    Why += NameOfClass(L, ClassId);
    Why += ", got ";
    Why += NameOfClass(L, Instance->ClassId);
    return false;
  }

  *Out = Instance->Pointer;
  return true;
}

bool ReadBasePointer(lua_State *L, int Index, TypeId ClassId,
                     void **Out) noexcept {
  if (lua_type(L, Index) != LUA_TUSERDATA)
    return false;

  Object *Instance = CheckedObject(L, Index);
  if (!Instance || !IsUsable(Instance))
    return false;

  Model *World = ModelFromLua(L);
  if (!World)
    return false;

  void *Pointer = Instance->Pointer;
  if (!World->RebaseTo(Instance->ClassId, ClassId, Pointer))
    return false;

  *Out = Pointer;
  return true;
}

bool StoreSharedPointer(lua_State *L, int Index, TypeId ClassId,
                        std::shared_ptr<void> &Out, std::string &Why) {
  if (lua_type(L, Index) != LUA_TUSERDATA) {
    Why = "expected ";
    Why += ClassId == NoType ? "an instance" : NameOfClass(L, ClassId);
    Why += ", got ";
    Why += LuaTypeName(L, Index);
    return false;
  }

  Object *Instance = CheckedObject(L, Index);
  if (!Instance) {
    Why = "expected an instance, got a foreign userdata";
    return false;
  }

  if (!IsUsable(Instance)) {
    Why = "the instance is no longer available";
    return false;
  }

  if (ClassId == NoType) {
    Why = "the expected class is not registered";
    return false;
  }

  void *Pointer = Instance->Pointer;
  Model *World = ModelFromLua(L);
  if (!World || !World->RebaseTo(Instance->ClassId, ClassId, Pointer)) {
    Why = "expected ";
    Why += NameOfClass(L, ClassId);
    Why += ", got ";
    Why += NameOfClass(L, Instance->ClassId);
    return false;
  }

  if (static_cast<ObjectTag>(Instance->Tag) != ObjectTag::Shared ||
      !Instance->Shared) {
    Why = "the instance is not shared";
    return false;
  }

  // Aliasing keeps the control block while pointing at the requested subobject.
  Out = std::shared_ptr<void>(Instance->Shared, Pointer);
  return true;
}

namespace {
// Pushes the instance kept under Key in the weak table at Ref, if there is one.
bool PushInterned(lua_State *L, int Ref, const void *Key) {
  if (Ref == LUA_NOREF)
    return false;
  lua_rawgeti(L, LUA_REGISTRYINDEX, Ref);
  lua_pushlightuserdata(L, const_cast<void *>(Key));
  lua_rawget(L, -2);
  lua_remove(L, -2);
  if (lua_type(L, -1) == LUA_TUSERDATA) {
    const Object *Instance = CheckedObject(L, -1);
    if (Instance)
      return true;
  }
  lua_pop(L, 1);
  return false;
}

// Keeps the instance on top of the stack under Key.
void RememberInterned(lua_State *L, int &Ref, const void *Key) {
  if (Ref == LUA_NOREF) {
    lua_createtable(L, 0, 8);
    lua_createtable(L, 0, 1);
    lua_pushstring(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    Ref = PinTop(L);
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, Ref);
  lua_pushlightuserdata(L, const_cast<void *>(Key));
  lua_pushvalue(L, -3);
  lua_rawset(L, -3);
  lua_pop(L, 1);
}

constexpr std::uint8_t kHandleInstance = 1;
} // namespace

bool PushHandleInstance(lua_State *L, const void *TypeToken, void *Subject,
                        const std::shared_ptr<LifetimeHandle::Control> &Control) {
  if (!Subject || !Control)
    return false;
  const ClassInfo *Info = ClassForToken(L, TypeToken);
  Runtime *R = RuntimeFromLua(L);
  if (!Info || !R)
    return false;
  if (PushInterned(L, R->HandlesRef, Control.get()))
    return true;
  Object *Instance = NewObject(L, *Info, ObjectTag::Borrowed);
  Instance->Pointer = Subject;
  Instance->Control = Control.get();
  // The instance keeps the control block alive, and marks itself a handle's.
  Instance->Shared = Control;
  Instance->Padding[0] = kHandleInstance;
  RememberInterned(L, R->HandlesRef, Control.get());
  return true;
}

bool ReadHandleInstance(lua_State *L, int Index, TypeId ClassId, void **Subject,
                        std::shared_ptr<LifetimeHandle::Control> &Control,
                        std::string &Why) {
  if (lua_type(L, Index) != LUA_TUSERDATA) {
    Why = std::string("expected a handle, got ") + LuaTypeName(L, Index);
    return false;
  }
  Object *Instance = CheckedObject(L, Index);
  if (!Instance || Instance->Padding[0] != kHandleInstance) {
    Why = "expected a handle, got an instance that is not one";
    return false;
  }
  if (!IsUsable(Instance)) {
    Why = "the handle is no longer available";
    return false;
  }
  void *Pointer = Instance->Pointer;
  Model *World = ModelFromLua(L);
  if (ClassId == NoType || !World ||
      !World->RebaseTo(Instance->ClassId, ClassId, Pointer)) {
    Why = "expected ";
    Why += ClassId == NoType ? "a registered class" : NameOfClass(L, ClassId);
    Why += ", got ";
    Why += NameOfClass(L, Instance->ClassId);
    return false;
  }
  *Subject = Pointer;
  Control = std::static_pointer_cast<LifetimeHandle::Control>(Instance->Shared);
  return true;
}

bool PushBorrowedInstance(lua_State *L, const void *TypeToken, void *Subject,
                          const void *LifetimeControl) {
  if (!Subject)
    return false;
  const ClassInfo *Info = ClassForToken(L, TypeToken);
  if (!Info)
    return false;
  if (Info->Interned && PushInterned(L, Info->InternRef, Subject))
    return true;

  // A pointer that arrives with no handle of its own takes its class's, if the
  // class was registered with one.
  void *Control = const_cast<void *>(LifetimeControl);
  if (!Control && Info->Lifetime)
    Control = Info->Lifetime.get();

  Object *Instance = NewObject(L, *Info, ObjectTag::Borrowed);
  Instance->Pointer = Subject;
  Instance->Control = Control;
  if (Info->Interned)
    RememberInterned(L, Info->InternRef, Subject);
  return true;
}

bool PushSharedInstance(lua_State *L, const void *TypeToken,
                        std::shared_ptr<void> Subject) {
  if (!Subject)
    return false;
  const ClassInfo *Info = ClassForToken(L, TypeToken);
  if (!Info)
    return false;

  if (Info->Interned && PushInterned(L, Info->InternRef, Subject.get())) {
    // The first return may have been borrowed. Keep the same Lua identity,
    // but retain ownership once a shared_ptr is returned for that object.
    Object *Instance = CheckedObject(L, -1);
    if (Instance && static_cast<ObjectTag>(Instance->Tag) ==
                        ObjectTag::Borrowed) {
      Instance->Shared = std::move(Subject);
      Instance->Control = nullptr;
      Instance->Tag = static_cast<std::uint8_t>(ObjectTag::Shared);
    }
    return true;
  }

  // Subject stays with this frame until the userdata exists, so a failed
  // allocation (which throws) still releases it.
  Object *Instance = NewObject(L, *Info, ObjectTag::Shared);
  Instance->Pointer = Subject.get();
  Instance->Shared = std::move(Subject);
  if (Info->Interned)
    RememberInterned(L, Info->InternRef, Instance->Pointer);
  return true;
}

bool PushOwnedInstance(lua_State *L, const void *TypeToken, void *Subject,
                       void (*Destroy)(void *)) {
  if (!Subject)
    return false;
  const ClassInfo *Info = ClassForToken(L, TypeToken);
  if (!Info)
    return false;

  Object *Instance = NewObject(L, *Info, ObjectTag::Owned);
  Instance->Pointer = Subject;
  Instance->Destroy = Destroy;
  return true;
}

bool PushInstanceByToken(lua_State *L, const void *TypeToken,
                         std::shared_ptr<void> Subject) {
  return PushSharedInstance(L, TypeToken, std::move(Subject));
}

namespace {
InvokeThunk DirectThunk(lua_State *L, int Index) {
  if (lua_type(L, Index) != LUA_TUSERDATA)
    return nullptr;
  if (lua_userdatatag(L, Index) != LUA_UTAG_LIMIT ||
      lua_objlen(L, Index) <
          static_cast<int>(sizeof(CallableHeader) + sizeof(lua_Destructor)))
    return nullptr;
  const auto *Header =
      static_cast<const CallableHeader *>(lua_touserdata(L, Index));
  return Header ? Header->Thunk : nullptr;
}

int IndexFallback(lua_State *L) {
  if (!lua_isnil(L, lua_upvalueindex(3))) {
    lua_pushvalue(L, lua_upvalueindex(3));
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 2);
    lua_call(L, 2, 1);
    return 1;
  }

  if (lua_type(L, 2) == LUA_TSTRING) {
    const Runtime *R = RuntimeFromLua(L);
    if (R && R->Settings.StrictMembers)
      luaL_error(L, "%s is not a valid member of %s", lua_tostring(L, 2),
                 lua_tostring(L, lua_upvalueindex(2)));
  }
  lua_pushnil(L);
  return 1;
}

bool NewIndexFallback(lua_State *L) {
  if (lua_isnil(L, lua_upvalueindex(3)))
    return false;

  lua_pushvalue(L, lua_upvalueindex(3));
  lua_pushvalue(L, 1);
  lua_pushvalue(L, 2);
  lua_pushvalue(L, 3);
  lua_call(L, 3, 0);
  return true;
}
} // namespace

int ClassIndex(lua_State *L) {
  if (lua_type(L, 2) != LUA_TSTRING)
    return IndexFallback(L);

  lua_pushvalue(L, 2);
  lua_rawget(L, lua_upvalueindex(1));
  if (lua_isfunction(L, -1))
    return 1;

  if (const InvokeThunk Thunk = DirectThunk(L, -1)) {
    void *Context = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return Thunk(L, Context);
  }

  lua_pop(L, 1);
  return IndexFallback(L);
}

namespace {
// Rebuilds Info.Methods from its members table. Only bound callables and plain
// C functions go in: they read their arguments from the stack as it is, so
// __namecall can run them in place. A C closure with upvalues of its own
// cannot, because inside __namecall the upvalues are __namecall's.
void RebuildMethods(lua_State *L, Model &World, ClassInfo &Info) {
  Info.Methods.clear();
  Info.MethodsGeneration = World.Generation();
  if (Info.MembersRef == LUA_NOREF)
    return;

  lua_checkstack(L, 8);
  if (Info.MethodAnchorsRef == LUA_NOREF) {
    lua_newtable(L);
    Info.MethodAnchorsRef = PinTop(L);
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, Info.MethodAnchorsRef);
  const int Anchors = lua_gettop(L);
  lua_rawgeti(L, LUA_REGISTRYINDEX, Info.MembersRef);
  const int Members = lua_gettop(L);

  lua_pushnil(L);
  while (lua_next(L, Members) != 0) {
    // Key at -2, value at -1.
    if (lua_type(L, -2) == LUA_TSTRING && lua_iscfunction(L, -1)) {
      const lua_CFunction Function = lua_tocfunction(L, -1);
      ClassInfo::MethodSlot Slot;
      const bool Bound =
          Function == &CallableTrampoline || Function == &OverloadDispatch;
      if (Bound && lua_getupvalue(L, -1, 1)) {
        void *Context = lua_touserdata(L, -1);
        lua_pop(L, 1);
        if (Context) {
          Slot.Context = Context;
          Slot.Thunk = Function == &OverloadDispatch
                           ? &OverloadThunk
                           : static_cast<CallableHeader *>(Context)->Thunk;
        }
      } else if (!Bound && !lua_getupvalue(L, -1, 1)) {
        Slot.Plain = Function;
      } else if (!Bound) {
        lua_pop(L, 1);
      }

      if (Slot.Thunk || Slot.Plain) {
        // Interned, so this is the same address lua_namecallatom reports for
        // the name, and the members table keeps the string alive.
        Info.Methods[static_cast<const void *>(lua_tostring(L, -2))] = Slot;
        lua_pushlightuserdata(L, Slot.Context
                                     ? Slot.Context
                                     : reinterpret_cast<void *>(Slot.Plain));
        lua_pushvalue(L, -2);
        lua_rawset(L, Anchors);
      }
    }
    lua_pop(L, 1);
  }
  lua_settop(L, Anchors - 1);
}
} // namespace

// obj:Name(...) on an instance. The receiver and arguments are already where a
// bound method reads them, so a method found in the class's method map runs in
// place. Anything else resolves the way obj.Name would, through __index (the
// one upvalue), and is called with the same arguments.
int ClassNamecall(lua_State *L) {
  const char *Name = lua_namecallatom(L, nullptr);
  if (Name && lua_type(L, 1) == LUA_TUSERDATA) {
    const Object *Instance = CheckedObject(L, 1);
    Model *World = Instance ? ModelFromLua(L) : nullptr;
    if (ClassInfo *Info = World ? World->Class(Instance->ClassId) : nullptr) {
      if (Info->MethodsGeneration != World->Generation())
        RebuildMethods(L, *World, *Info);
      const auto Found = Info->Methods.find(static_cast<const void *>(Name));
      if (Found != Info->Methods.end()) {
        const ClassInfo::MethodSlot Slot = Found->second;
        return Slot.Plain ? Slot.Plain(L) : Slot.Thunk(L, Slot.Context);
      }
    }
  }

  if (!Name)
    luaL_error(L, "__namecall is only for method calls");

  const int Arguments = lua_gettop(L);
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_pushvalue(L, 1);
  lua_pushstring(L, Name);
  lua_call(L, 2, 1);
  if (lua_isnil(L, -1))
    luaL_error(L, "attempt to call a nil value (method '%s')", Name);
  lua_insert(L, 1);
  lua_call(L, Arguments, LUA_MULTRET);
  return lua_gettop(L);
}

int ClassNewIndex(lua_State *L) {
  if (lua_type(L, 2) != LUA_TSTRING) {
    if (NewIndexFallback(L))
      return 0;

    luaL_error(L, "%s is not a writable member of %s", luaL_typename(L, 2),
               lua_tostring(L, lua_upvalueindex(2)));
  }

  const char *Key = lua_tostring(L, 2);
  lua_pushvalue(L, 2);
  lua_rawget(L, lua_upvalueindex(1));
  if (const InvokeThunk Thunk = DirectThunk(L, -1)) {
    void *Context = lua_touserdata(L, -1);
    lua_pop(L, 1);
    lua_remove(L, 2);
    return Thunk(L, Context);
  }

  if (lua_isfunction(L, -1)) {
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 3);
    lua_call(L, 2, 0);
    return 0;
  }
  lua_pop(L, 1);
  if (NewIndexFallback(L))
    return 0;

  luaL_error(L, "%s is not a writable member of %s", Key,
             lua_tostring(L, lua_upvalueindex(2)));
}

// instance:IsA("Name") walks the base chain of the instance's own class.
int ClassIsA(lua_State *L) {
  if (lua_type(L, 1) != LUA_TUSERDATA || lua_type(L, 2) != LUA_TSTRING) {
    luaL_error(L, "IsA expects an instance and a class name");
  }

  Object *Instance = CheckedObject(L, 1);
  if (!Instance) {
    luaL_error(L, "IsA expects an instance");
  }

  Model *World = ModelFromLua(L);
  if (!World) {
    lua_pushboolean(L, 0);
    return 1;
  }

  std::size_t Length = 0;
  const char *Name = lua_tolstring(L, 2, &Length);
  const std::string_view Wanted(Name ? Name : "", Length);
  lua_pushboolean(L, World->DerivesFrom(Instance->ClassId, Wanted));
  return 1;
}

int ClassIter(lua_State *L) {
  lua_pushvalue(L, lua_upvalueindex(1));
  luna::detail::PushClosure(L, &ClassIterStep, nullptr, 1);
  lua_pushvalue(L, 1);
  lua_pushinteger(L, 0);
  return 3;
}

int ClassIterStep(lua_State *L) {
  const int Control =
      lua_type(L, 2) == LUA_TNUMBER ? static_cast<int>(lua_tointeger(L, 2)) : 0;

  lua_pushvalue(L, lua_upvalueindex(1));
  lua_pushvalue(L, 1);
  lua_pushinteger(L, Control);
  lua_call(L, 2, 1);
  if (lua_isnil(L, -1)) {
    lua_pop(L, 1);
    return 0;
  }

  lua_pushinteger(L, Control + 1);
  lua_insert(L, -2);
  return 2;
}
} // namespace detail
} // namespace luna
