# Signals and delegates

A delegate holds one script function so the host can call it later. A signal is a list of handlers, host functions and script functions, that the host fires; a script can connect to it or wait for its next fire. A script signal is the same idea for signals scripts make themselves. This page covers all three.

```cpp
luna::Signal<void(double)> changed;
changed.Attach(state);
luna::RegisterSignal(state.Bindings(), "Changed", luna::StableTypeKey("app.Changed"),
                     changed);

changed.Connect([](double value) { redraw(value); });   // a host handler
changed.Fire(2.0);
```

```lua
Changed:Connect(function(value) print("changed to", value) end)
local value = Changed:Wait()   -- parks until the next Fire
```

## Delegates

A `luna::Delegate<R(A...)>` parameter keeps the function a script passes:

```cpp
luna::Delegate<void(double)> onChange;

registry.Register("OnChange", [&onChange](luna::Delegate<void(double)> handler) {
  onChange = handler;
});

// later, from the host:
const luna::DelegateCallResult result = onChange.Invoke(3.5);
if (!result.IsSuccess())
  std::printf("handler failed: %s\n", result.Diagnostic().c_str());
```

```lua
OnChange(function(value) print("changed to", value) end)
```

| Call | What it does |
| --- | --- |
| `IsBound()` | Whether a function is held and its state is alive |
| `Invoke(args...)` | Calls the function and returns a result. An error in it comes back in the result; it does not reach the host as an exception. |
| `Spawn(args...)` | Runs the function as a task now, until its first wait. Returns the task handle. |
| `Defer(args...)` | Starts it as a task at the next `Tick` |
| `SpawnAfter(seconds, args...)` | Starts it as a task after `seconds` |

| Result call | What it does |
| --- | --- |
| `IsSuccess()` | Whether the call ran without error |
| `Diagnostic()` | The error text, or empty |
| `Value()`, `ValueOr(fallback)` | The function's result, for a delegate whose return type is not `void` |

For a non-`void` `R`, `Invoke` returns a `DelegateReturn<R>`. A result that cannot be converted to `R` fails the call.

### How Invoke runs

`Invoke` runs the function on a thread of its own, separate from the coroutine of the script that handed it over. The state keeps one spare thread for this and reuses it; only an `Invoke` made while another is running makes a new one. That is what makes a delegate safe to keep:

- it works after the script that registered it has finished;
- it works while that script is suspended, without disturbing it;
- it cannot `wait`, because the host called it and there is no task to suspend. `wait` raises `cannot wait here` instead of doing nothing. A handler that needs to wait should be started with `Spawn`, `Defer` or `SpawnAfter`.

When `StateOptions::InstructionBudget` is nonzero, each host-initiated `Invoke` gets its own full budget. Exhausting it fails the call with `instruction budget exhausted`, and the same delegate can run again afterward. An `Invoke` made while a script is already running instead uses the outer script's remaining budget, so nested callbacks cannot reset the limit. A host `RequestInterrupt` is not cleared by `Invoke`.

A delegate releases its function when its last copy is destroyed, which has to happen on the state's thread. Release delegates before the state, or on the same thread.

## Signals

`luna::Signal<void(A...)>` is declared and fired by the host.

```cpp
luna::Signal<void(double)> changed;
changed.Attach(state);   // needed for Wait

luna::Connection token = changed.Connect([](double value) { redraw(value); });
changed.Fire(2.0);
token.Disconnect();      // can be called more than once
```

| Call | What it does |
| --- | --- |
| `Connect(std::function<void(A...)>)` | Adds a host handler and returns a `Connection` |
| `Connect(Delegate<void(A...)>)` | Adds a script handler and returns a `Connection` |
| `Fire(args...)` | Runs every handler and returns a `FireReport` |
| `HandlerCount()` | How many handlers are connected |
| `Clear()` | Removes every handler |
| `Attach(state)` | Tells the signal which state's waiters to wake |
| `AttachedState()` | That state, or `nullptr` if none or it is gone |

`Connection::Connected()` says whether a connection is still live, including after `Clear()` or the signal's destruction. Copies share the same connection, so disconnecting one copy also disconnects the others. `Disconnect()` can be called more than once.

### Firing

```cpp
struct FireReport {
  std::size_t Invoked;
  std::size_t Failed;
  std::string FirstError;
  bool IsClean() const;
};
```

`Fire` runs the handlers in the order they were connected, in place, without copying the list:

- A handler that throws, or a script handler that errors, is counted in `Failed` and its message kept in `FirstError`. The other handlers still run.
- A handler may disconnect itself or another handler during a fire. A handler disconnected before its turn does not run.
- A handler connected during a fire runs from the next fire.
- Each handler gets its own copy of the arguments.

After the handlers, `Fire` wakes anything waiting on the signal, so a waiter sees the state after the fire.

### Exposing a signal to scripts

```cpp
luna::RegisterSignal(registry, "Changed", luna::StableTypeKey("app.Changed"), changed);
```

This registers a class for the signal and publishes the signal at `Changed`. The `Signal` object must outlive the state's use of it, because it is published as a borrowed instance.

| Script call | What it does |
| --- | --- |
| `Changed:Connect(fn)` | Connects a script function and returns an id |
| `Changed:Disconnect(id)` | Disconnects it. Returns whether it was connected. |
| `Changed:GetHandlerCount()` | How many handlers there are |
| `Changed:Wait()` | Parks the script until the next `Fire`, and returns the fired values |

A script handler connected through a typed signal runs as a task (`Delegate::Spawn`), so it may wait. Its failure goes to `OnTaskError`, not into the `FireReport`, which counts host handlers.

`Wait` parks the script with no wake time, so only a fire resumes it. A signal with several arguments returns them all: `local n, text = Both:Wait()`. `Wait` needs the signal attached to the state. `Execute` of a script that waits returns at once with `IsPending()` true.

```cpp
(void)state.Spawn("local v = Changed:Wait() print(v)");
changed.Fire(7.0);
state.Tick(0.0);   // the waiter resumes; v is 7
```

## Script signals

`luna::Signal` is typed: its handlers take the arguments the host declared. `luna::ScriptSignal` carries whatever is fired, and gives scripts the signal API they expect. Scripts can make their own.

```cpp
luna::RegisterScriptSignals(registry);   // the Signal and Connection classes

luna::ScriptSignal changed("Changed");
registry.RegisterValue("Changed", [changed] { return changed; });   // copies share handlers

changed.Fire("a", 1);
changed.Connect([](const luna::ValuePack &values) { /* host handler */ });
```

| Script call | What it does |
| --- | --- |
| `Signal.new(name?)` | Makes a signal |
| `s:Connect(fn)`, `s:ConnectParallel(fn)` | Connects `fn(...)` and returns a connection |
| `s:Once(fn)` | The same, disconnected after it first runs |
| `s:Wait()` | Parks the script and returns the fired values |
| `s:Fire(...)` | Fires it |
| `s:DisconnectAll()` | Disconnects every handler |
| `s.ConnectionCount`, `s.Name` | Properties |
| `conn:Disconnect()`, `conn.Connected` | The connection |

| Host call | What it does |
| --- | --- |
| `ScriptSignal(name)` | Makes a signal. Copies share one list of handlers. |
| `Fire(values...)`, `Fire(ValuePack)` | Fires it |
| `Connect(handler[, once])` | Connects a host function, or a `Delegate<void(ValuePack)>` |
| `ConnectionCount()`, `DisconnectAll()` | As in scripts |
| `Bind(vm)` | Tells it which state scripts wait in, for a signal only the host uses. A call from a script does this itself. |

A script handler runs as a task of its own, so it can wait. Handlers connected during a fire run from the next fire. A script signal needs no `Attach`.

### Names

```cpp
luna::ScriptSignalNames names;
names.Signal = "Signal";           // the global scripts use
names.SignalType = "Event";        // what typeof reports, defaults to the name
names.Connection = "Connection";
names.ConnectionType = "Link";
luna::RegisterScriptSignals(registry, names);
```

## Lifetime

A `Signal` holds the state's internal runtime and a liveness token, not the `State` itself, so it keeps working when the state is moved. If the state is destroyed, `Fire` still runs host handlers and has nobody to wake.

---

[← Previous: Async tasks and promises](async.md) · [Documentation index](README.md) · [Next: Reading and calling from the host →](reading-and-calling-from-the-host.md)
