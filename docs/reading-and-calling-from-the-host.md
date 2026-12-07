# Reading and calling from the host

The host can read a script's globals, assign them and call its functions without running a chunk. This page covers `Get`, `Set` and `Call`, the `Outcome` they return, and keeping a script function for later.

```cpp
state.Execute("Config = { speed = 4 }  function Add(a, b) return a + b end");

const luna::Outcome<double> speed = state.Get<double>("Config.speed");
if (speed)
  std::printf("%g\n", speed.Value());

state.Set("Config.speed", 9.5);
const double sum = state.Call<double>("Add", 2, 3).ValueOr(0.0);
```

## Get, Set and Call

Paths are dotted. `"Config.nested.depth"` reads `Config`, then `nested`, then `depth`.

| Call | What it does |
| --- | --- |
| `Get<T>(path)` | Reads the value at `path` as a `T`. Any type in the [conversion table](values-and-conversion.md#the-conversion-table) works, containers included. Use `std::optional<T>` for a field that may be missing. |
| `Set(path, value)` | Assigns the value. Every table before the last segment must exist; the last field is created if it does not. |
| `Call<R>(path, args...)` | Calls the function at `path` and reads its first result as an `R` |
| `Call(path, args...)` | The same, ignoring results |

String literals are passed as text. With `StateOptions::IsolateGlobals`, these calls read and write the globals scripts see, not the table the host registered into.

## Outcome

Each call returns a `luna::Outcome<T>`, which holds either a value or an `ErrorDiagnostic`. `Outcome<void>` holds only the error.

| Call | What it does |
| --- | --- |
| `IsSuccess()`, `explicit operator bool` | Whether there is a value |
| `Value()` | The value. Only valid after `IsSuccess()`. |
| `ValueOr(fallback)` | The value, or `fallback` on failure |
| `Diagnostic()` | The `ErrorDiagnostic`, or null on success |
| `Message()` | The failure as `chunk:line: message`, or empty |

A failure can be a missing parent (`'Config' is nil`), a malformed path, a value of the wrong type, something that is not a function, an error in the script, or `Interrupted` while a [stop is pending](safety-and-limits.md#interrupting-a-script).

## Calls run to the end

`Call` runs the function on a coroutine of its own and returns when it ends, like [`Delegate::Invoke`](signals-and-delegates.md#how-invoke-runs). The function cannot `wait`. To run a function that waits, keep it as a delegate and start it with `Spawn`.

## Keeping a function

`Get` can read a delegate, which keeps the function for later calls:

```cpp
auto add = state.Get<luna::Delegate<double(double, double)>>("Add");
const double five = add.Value().Invoke(2, 3).ValueOr(0.0);
```

---

[← Previous: Signals and delegates](signals-and-delegates.md) · [Documentation index](README.md) · [Next: Modules →](modules.md)
