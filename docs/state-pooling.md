# State pooling

Making a `State` opens the standard libraries and runs every registration, which takes about 0.3 ms for a hundred bindings and more for a real API. A `StatePool` makes each state once, lends it out to run scripts, and resets it when it comes back, so the next borrower starts clean without paying for a new VM. This page covers the pool, what a reset clears and what it cannot, and the pieces the pool is built from.

```cpp
luna::StatePoolOptions options;
options.Setup = [](luna::State &state) {
  RegisterGameApi(state.Bindings());
  state.SetModuleResolver(luna::DirectoryResolver("scripts"));
};
luna::StatePool pool(options);

{
  luna::StatePool::Lease lease = pool.Acquire();
  lease->Execute(playerScript, "player.luau");
}   // the state goes back to the pool and is reset
```

`#include <luna/pool.hpp>`, or `<luna/luna.hpp>`.

## The pool

| Option | Default | Meaning |
| --- | --- | --- |
| `Options` | `StateOptions{}` | The options every state is made with. `IsolateGlobals` and `Sandbox` are always turned on. |
| `Setup` | none | Registers the bindings and sets the module loader or resolver. Runs once per state, after which the state's configuration is locked. |
| `OnRelease` | none | Runs as a lease comes back, before the reset. An exception from it is swallowed. |
| `MaxIdle` | 4 | How many returned states the pool keeps. A state coming back when this many are idle is destroyed. |

| Call | What it does |
| --- | --- |
| `Acquire()` | Returns a lease on an idle state, or on a new one after running `Setup`. An exception from `Setup` reaches the caller. |
| `Prewarm(count)` | Makes states until `count` are idle, up to `MaxIdle` |
| `Idle()` | How many states are waiting |
| `Leased()` | How many are lent out |
| `Created()` | How many have ever been made |

A `Lease` can be moved and not copied, and works like a pointer to its state: `lease->Execute(...)`, `*lease`, `lease.Get()`. It is false when empty. Destroying it, or calling `Release()`, gives the state back. A lease can outlive its pool.

The pool is safe to use from several threads. Each lease is one state, used by one thread at a time, and taking and returning states is locked.

## What a reset clears

A state that comes back has `OnRelease` called on it, then `Reset()`:

| Left by the last lease | After the reset |
| --- | --- |
| Globals scripts set | Gone. Scripts write to a table of their own (`IsolateGlobals`), and the reset starts a new one. |
| The standard library and the bindings | Unchanged. `Sandbox` makes them read-only to scripts, and the locked configuration refuses commits. |
| Tasks, waiting or parked | Cancelled |
| Wakes and promise settles posted from other threads | Dropped |
| Modules `require` loaded | Forgotten, so the next `require` runs them again |
| The clock, the failed-task count, call statistics | Back to zero |
| The profiler and a debugger | Stopped and detached |
| A pending `RequestInterrupt` | Cleared |
| Garbage | Collected |

The reset cannot reach what the host keeps: a `Delegate` it held on to, a script handler connected to a host `Signal`, a `Handle` it gave out. Clear those in `OnRelease`, or keep them per lease. A `Chunk` loaded during a lease keeps that lease's globals, so load it again on the next one.

A state returned from inside its own script (a lease released by a function the script called) cannot be reset at that moment. The pool sets it aside and resets it on a later `Acquire` from the same thread, once the script has returned. If a reset fails for any other reason, the state is discarded instead of lent out again.

## Without a pool

The pool is built from three pieces, which work on any state:

| Piece | What it does |
| --- | --- |
| `StateOptions::IsolateGlobals` | Globals that scripts set go into a table of their own, which reads through to the real globals. The host's `Get`, `Set` and `Call` use that table too. |
| `State::Reset()` | Clears everything in the table above. Without `IsolateGlobals`, script globals stay. Returns false, and does nothing, while a script is running. |
| `State::LockConfiguration()` | Refuses every later commit, `SetModuleLoader` and `SetModuleResolver` |

## What it costs

Lending a state, running a short script and taking it back costs about 13 µs, against about 300 µs to make a state with a hundred bindings and run the same script. Most of a return is the full garbage collection. With `IsolateGlobals`, a global read or written by a script goes through the script's own table, which the benchmark measures at the same cost as a plain state; library functions are found as before.

---

[← Previous: Hot reloading](hot-reloading.md) · [Documentation index](README.md) · [Next: Safety and limits →](safety-and-limits.md)
