# Object handles

The ownership models in [Classes and userdata](classes-and-userdata.md#ownership) decide who frees an object. Two more tools manage how scripts see the objects the host owns: a `Handle<T>` for each object, revocable on its own, and interned classes, which give a script one instance per object.

`#include <luna/handle.hpp>` (or `<luna/luna.hpp>`).

## Handles

```cpp
luna::Handle<Enemy> handle(&enemy);            // the host still owns enemy

registry.Register("target", [&] { return handle; });
registry.Register("hit", [](luna::Handle<Enemy> who, double damage) {
  if (who) who->Health -= damage;
});

// the enemy dies:
handle.Invalidate();
```

```lua
local e = target()
assert(e == target())       -- one instance per handle
hit(e, 10)
-- after Invalidate: e.Health fails with "the instance is no longer available"
```

| Member | Meaning |
| --- | --- |
| `Handle(object)` | A handle on an object the host owns, with a lifetime of its own |
| `IsValid()`, `explicit operator bool` | Not invalidated |
| `Get()`, `->`, `*` | The object, or null once invalidated |
| `Invalidate()` | Revokes the object: every script reference fails from then on. Call it before the object goes away. |
| `==` | The same handle (copies are equal) |

Returned to a script, a handle becomes a borrowed instance of `T`. Every copy of one handle becomes **the same** instance, so a script can compare instances and key tables by them. Taken as a parameter, a `Handle<T>` gives the host back the handle a script holds, invalidated or not, so the host can tell; an instance that did not come from a handle is refused with `expected a handle`. A derived class's handle is accepted where a base is expected.

`ClassBuilder::BorrowedFrom(lifetime)` ties a whole class to one `LifetimeHandle`; a `Handle` gives each object its own. The instance keeps the handle's control block alive, so a script can hold an instance after the host dropped every copy of the handle; it then fails once invalidated, and points at nothing the host freed.

In generated definitions, `Handle<T>` is declared as `T`.

## Interned classes

```cpp
registry.RegisterClass<Node>("Node").Interned()...;
```

An interned class hands a script the same instance every time the same object is returned by pointer, reference or `shared_ptr`, so `parent() == parent()` holds and an instance can key a table. Without it each return makes a new instance, and two instances of one object are not `==`. A copy returned by value is a new object, so it is always a new instance.

Instances are kept in a table with weak values, one per class, keyed by the object's address: an instance nothing in the script holds is collected as before, and the next return makes a new one. The same object returned as a base and as a derived class is two instances, one per class.

## Costs

Classes that are not interned, and states that never return a handle, do exactly what they did. Returning a handle finds the instance its object already has, about 10 ns more than making a new borrowed instance; an interned class adds the same lookup to each return.

---

[← Previous: Classes and userdata](classes-and-userdata.md) · [Documentation index](README.md) · [Next: Tasks and scheduling →](tasks-and-scheduling.md)
