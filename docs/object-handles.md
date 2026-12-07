# Object handles

Some host objects live and die on their own schedule, such as an enemy that can be destroyed in the middle of a frame. A `luna::Handle<T>` lets the host revoke one such object for every script at once, and gives each object one instance in the scripts. Interned classes give the same one-instance rule to plain pointer and `shared_ptr` returns. This page covers both.

```cpp
luna::Handle<Enemy> handle(&enemy);   // the host still owns enemy

registry.Register("target", [&] { return handle; });
registry.Register("hit", [](luna::Handle<Enemy> who, double damage) {
  if (who)
    who->Health -= damage;
});

// later, when the enemy dies:
handle.Invalidate();
```

```lua
local e = target()
assert(e == target())   -- one instance per handle
hit(e, 10)
-- after Invalidate, e.Health fails with "the instance is no longer available"
```

`#include <luna/handle.hpp>`, or `<luna/luna.hpp>`. `T` must be a registered class.

## Handle

| Call | What it does |
| --- | --- |
| `Handle(object)` | Makes a handle on an object the host owns, with a lifetime of its own |
| `IsValid()`, `explicit operator bool` | True until invalidated |
| `Get()`, `->`, `*` | The object, or null once invalidated |
| `Invalidate()` | Revokes the object for scripts. Call it before the object goes away. |
| `==` | True for copies of the same handle |

Copies of a handle share one lifetime. Invalidating any copy invalidates them all.

## How scripts see a handle

Returned to a script, a handle becomes a borrowed instance of `T`. Every copy of one handle becomes the same instance, so scripts can compare instances with `==` and use them as table keys.

Taken as a parameter, a `Handle<T>` gives the host back the handle the script holds, whether it is still valid or not, so the host can check. An instance that did not come from a handle is refused with `expected a handle`. A handle to a derived class is accepted where a base is expected.

After `Invalidate()`, every read, write or method call through the instance fails with `the instance is no longer available`. Other objects of the same class carry on.

The instance keeps the handle's lifetime record alive. A script can hold the instance after the host dropped every copy of the handle; it fails once invalidated, and never reaches freed memory as long as the host invalidates before destroying the object.

In generated definitions, `Handle<T>` is declared as `T`.

## Handles and the other ownership models

| Tool | Revokes |
| --- | --- |
| A raw `T *` or `T &` return | Nothing. The script can outlive the object. |
| `ClassBuilder::BorrowedFrom(lifetime)` | Every borrowed instance of the class at once |
| `RegisterValue(..., OwnershipPolicy::Borrowed(lifetime))` | One published instance |
| `Handle<T>` | One object, wherever it was returned |

## Interned classes

```cpp
registry.RegisterClass<Node>("Node").Interned() /* ... */;
```

An interned class gives a script the same instance every time the same object is returned by pointer, reference or `shared_ptr`. `node:Parent() == node:Parent()` holds, and an instance works as a table key. Without `Interned()`, each return makes a new instance, and two instances of one object are not `==`.

A copy returned by value is a new object, so it is always a new instance.

luna keeps the instances in one table per class, keyed by the object's address, with weak values. An instance no script holds is collected as usual, and the next return makes a new one. The same object returned once as a base class and once as a derived class is two instances, one for each class.

## What it costs

Classes that are not interned and programs that never return a handle do exactly what they did before. Returning a handle looks up the instance its object already has, about 10 ns more than making a new borrowed instance; an interned class adds the same lookup to each return. The benchmark "return a handle, against a borrowed pointer" measures it.

---

[← Previous: Classes and userdata](classes-and-userdata.md) · [Documentation index](README.md) · [Next: Tasks and scheduling →](tasks-and-scheduling.md)
