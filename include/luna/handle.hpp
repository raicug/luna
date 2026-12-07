#pragma once

// Handles to native objects the host owns: each object can be revoked on its
// own, and a script always sees one instance per object.

#include <luna/bound.hpp>
#include <luna/convert.hpp>
#include <luna/fwd.hpp>

#include <atomic>
#include <memory>
#include <string>

namespace luna {
template <class T> class Handle;

namespace detail {
bool PushHandleInstance(lua_State *L, const void *TypeToken, void *Subject,
                        const std::shared_ptr<LifetimeHandle::Control> &Control);
bool ReadHandleInstance(lua_State *L, int Index, TypeId ClassId, void **Subject,
                        std::shared_ptr<LifetimeHandle::Control> &Control,
                        std::string &Why);
} // namespace detail

// A host object, by pointer, with a revocable lifetime of its own. Returned to
// a script it becomes a borrowed instance; every handle copy of one object
// becomes the same instance, so == and table keys work. Invalidate() makes
// every script reference fail with "the instance is no longer available",
// while other objects of the class carry on. Taken as a parameter, it gives the
// host back the handle a script holds. T must be a registered class.
template <class T> class Handle {
public:
  Handle() = default;
  explicit Handle(T *Object)
      : Object_(Object),
        Control_(Object ? std::make_shared<LifetimeHandle::Control>()
                        : nullptr) {}

  [[nodiscard]] bool IsValid() const noexcept {
    return Control_ && Control_->Alive.load(std::memory_order_acquire);
  }
  [[nodiscard]] explicit operator bool() const noexcept { return IsValid(); }
  // The object, or null once invalidated.
  [[nodiscard]] T *Get() const noexcept { return IsValid() ? Object_ : nullptr; }
  [[nodiscard]] T *operator->() const noexcept { return Get(); }
  [[nodiscard]] T &operator*() const noexcept { return *Get(); }

  // Revokes the object for scripts. Call it before the object goes away.
  void Invalidate() noexcept {
    if (Control_)
      Control_->Alive.store(false, std::memory_order_release);
  }

  [[nodiscard]] bool operator==(const Handle &Other) const noexcept {
    return Control_ == Other.Control_;
  }

private:
  Handle(T *Object, std::shared_ptr<LifetimeHandle::Control> Control)
      : Object_(Object), Control_(std::move(Control)) {}

  T *Object_ = nullptr;
  std::shared_ptr<LifetimeHandle::Control> Control_;
  friend struct detail::CustomCodec<Handle<T>, void>;
};

namespace detail {
template <class T> struct CustomCodec<Handle<T>, void> {
  static constexpr bool Enabled = true;
  static_assert(IsClassType<T>, "luna: a Handle needs a registered class");

  static bool Read(lua_State *L, int Index, Handle<T> &Out, ArgError &Error) {
    void *Subject = nullptr;
    std::shared_ptr<LifetimeHandle::Control> Control;
    std::string Why;
    if (!ReadHandleInstance(
            L, Index,
            ClassIdForToken(L, static_cast<const void *>(&TypeToken<T>)),
            &Subject, Control, Why)) {
      Error.Set(std::move(Why));
      return false;
    }
    Out = Handle<T>(static_cast<T *>(Subject), std::move(Control));
    return true;
  }

  static bool Accepts(lua_State *L, int Index) {
    Handle<T> Probe;
    ArgError Ignored;
    return Read(L, Index, Probe, Ignored);
  }

  static int Write(lua_State *L, const Handle<T> &Value) {
    if (!Value.Control_ || !Value.Object_) {
      lua_pushnil(L);
      return 1;
    }
    if (!PushHandleInstance(L, static_cast<const void *>(&TypeToken<T>),
                            static_cast<void *>(Value.Object_), Value.Control_))
      throw MarshalError("the handle's class is not registered");
    return 1;
  }

  static void Describe(std::string &Out) {
    AppendClassReference(Out, static_cast<const void *>(&TypeToken<T>));
  }
};
} // namespace detail
} // namespace luna
