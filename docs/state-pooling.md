# State pooling

Making a `State` opens the standard libraries and runs every registration: about 0.3 ms for a hundred bindings, and more for a real API. A `StatePool` makes each state once, leases it to run scripts, and resets it when it comes back, so the next lease starts clean without paying for a new VM.

`#include <luna/pool.hpp>` (or `<luna/luna.hpp>`).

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
}   // the state goes back to the pool, reset
```

## The pool

| `StatePoolOptions` | Meaning |
| --- | --- |
| `Options` | The `StateOptions` every state is made with. `IsolateGlobals` and `Sandbox` are turned on. |
| `Setup` | Registers the bindings and sets the module loader or resolver. Runs once per state; then the state's configuration is locked. |
| `OnRelease` | Runs as a lease comes back, before the reset |
| `MaxIdle` | States kept for later leases (4); one more coming back is destroyed |

| `StatePool` | Meaning |
| --- | --- |
| `Acquire()` | An idle state if there is one, else a new one, set up. An exception `Setup` throws reaches the caller. |
| `Prewarm(count)` | Makes states until `count` are idle |
| `Idle()`, `Leased()`, `Created()` | How many are waiting, out, and ever made |

A `Lease` is move-only and works like a pointer to its `State`. Destroying it, or `Release()`, gives the state back. The pool is safe from several threads: each lease is one state, which one thread uses at a time, and acquiring and returning are guarded. A lease can outlive its pool.

## What a reset clears

A state that comes back has `Reset()` called on it, after `OnRelease`:

| Left by the last lease | After the reset |
| --- | --- |
| Globals scripts set | Gone: scripts write to a table of their own (`IsolateGlobals`), and the reset starts a new one |
| The standard library, the bindings | Unchanged: `Sandbox` makes them read-only to scripts, and the locked configuration refuses commits |
| Tasks, waiting or parked | Cancelled |
| Wakes and promise settles posted from other threads | Dropped |
| Modules `require` loaded | Forgotten: the next `require` runs them again |
| The clock, failed-task count, call statistics | Zero |
| The profiler, a debugger | Stopped, detached |
| Garbage | Collected |
| A pending `RequestInterrupt` | Cleared |

What the reset cannot reach is the host's own state: a `Delegate` the host kept, a script handler connected to a host `Signal`, a `Handle` it gave out. Clear those in `OnRelease`, or keep them per lease. A `Chunk` loaded during a lease keeps that lease's globals; load it again.

A state returned from inside its own script (a lease destroyed by a callable the script called) cannot be reset then. The pool sets it aside, and resets it on a later `Acquire` from the same thread, once its script has returned.

## Without a pool

The pieces work alone:

| Call | Meaning |
| --- | --- |
| `StateOptions::IsolateGlobals` | Globals scripts set go to a table of their own that reads through to the real globals. The host's `Get`, `Set` and `Call` use it too. |
| `State::Reset()` | Clears what the table above lists. Without `IsolateGlobals`, script globals stay. False, and nothing done, while a script runs. |
| `State::LockConfiguration()` | Refuses every later commit, `SetModuleLoader` and `SetModuleResolver` |

## Costs

A lease, a short script and a return take about 17 µs, against about 320 µs to make a state with a hundred bindings and run the same script; the benchmark gate holds the pooled path below the fresh one. Most of a return is the full collection. With `IsolateGlobals`, a global a script reads or writes goes through its own table; library functions resolve as before, and the gate holds global access to the cost of a plain state.

---

[← Previous: State and lifetime](state-and-lifetime.md) · [Documentation index](README.md) · [Next: Registering functions →](registering-functions.md)
