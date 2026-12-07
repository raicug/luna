# Errors and results

Every call that can fail returns something you can inspect. Nothing in the public API throws for a failure it can describe, and a host exception never unwinds through the VM. This page covers the result types, `ErrorDiagnostic`, and every failure message luna produces, grouped by where it comes from.

```cpp
const luna::ExecutionResult result = state.Execute(source, "boot.luau");
if (!result) {
  std::printf("%s\n", result.Message().c_str());   // boot.luau:3: ...
  if (const luna::ErrorDiagnostic *error = result.Diagnostic())
    std::printf("%s\n", error->Traceback().c_str());
}
```

## Result types

| Type | Returned by |
| --- | --- |
| `RegistrationResult` | `Register`, `RegisterFunction`, `RegisterValue`, every builder's `Commit()` and `Stage()`, `SetModuleLoader`, `SetModuleResolver` |
| `ExecutionResult` | `Execute`, `ExecuteFile`, `Chunk::Call`, `ReloadModule`, `Await` |
| `Outcome<T>` | `Get`, `Set`, `Call`, `Serialize`, `Deserialize`, `ToJson`, `FromJson`, `PausedScript::Evaluate` |
| `TaskHandle` | `SpawnTask`, `Track`, `Chunk::Start`: `Status()` and `Error()` once the task ends |
| `DelegateCallResult`, `DelegateReturn<R>` | `Delegate::Invoke` |
| `TaskFailure` | `StateOptions::OnTaskError` |
| `FireReport` | `Signal::Fire` |

`RegistrationResult`, `ExecutionResult` and `Outcome<T>` share these calls:

| Call | What it does |
| --- | --- |
| `IsSuccess()`, `explicit operator bool` | Whether it worked |
| `Message()` | The failure as `chunk:line: message`, or empty on success |
| `Diagnostic()` | The full `ErrorDiagnostic`, or null on success |

`ExecutionResult` adds `IsInterrupted()`, for a script stopped by an interrupt or a budget, and `IsPending()`, for a success whose script is parked on an event and will finish on a later `Tick`.

Results and diagnostics can be written to a `std::ostream`. A diagnostic writes `Where()`; a result writes `ok` or its `Message()`:

```cpp
std::cerr << state.Bindings().Register("F", f) << '\n';   // ok
```

## ErrorDiagnostic

| Call | What it does |
| --- | --- |
| `Category()` | An `ErrorCategory` |
| `Message()` | The text, including any `chunk:line:` prefix Luau added |
| `Chunk()`, `Line()` | The chunk name and line, split out of the prefix. `Line()` is 0 when there is none. |
| `HasLocation()` | Whether a line was found |
| `Where()` | `chunk:line: message`, without repeating a prefix the message already has |
| `Traceback()` | The stack where the error was raised, or empty |

| `ErrorCategory` | Meaning |
| --- | --- |
| `None` | No error |
| `Compile` | The source did not compile |
| `Runtime` | The script raised an error, a function failed, or memory ran out |
| `Interrupted` | `RequestInterrupt`, the instruction budget or a task budget stopped the script |
| `Registration` | A commit or a loader change was refused |

### Tracebacks

A task that fails keeps its frames, so the traceback is read from the failed coroutine, once, and only for an error that reaches the host. An error a script catches with `pcall` costs no traceback. The text lists each frame's chunk and line, such as `luna:2` for a script's own `error(...)`, and names bound functions by their registered names.

## Argument errors

A call that passes the wrong thing fails with the function, the position and what was expected:

```text
luna:1: argument 1 of NeedsNumber: expected a number, got string
luna:1: argument 1 of ns.get: expected ns.Point, got ns.Bag
luna:1: argument 1 of give: expected a handle, got an instance that is not one
```

An overload set reports `no overload of 'Describe' accepts 2 arguments`. A script can catch any of these with `pcall`.

## Registration refusals

A refused commit publishes nothing.

| Message contains | Cause |
| --- | --- |
| `invalid name` | A name that is empty or has an empty segment (`"a..b"`, `".a"`) |
| `duplicate registration for 'X' in one commit` | Two functions, classes, enums or constants with one name in one batch |
| `has no type token` | A class staged without a type |
| `enum 'X' has no values` | An enum with no enumerators |
| `aliases 'Y', which is not one of its values` | An enum alias to something that is not there |
| `produced no value` | A `RegisterValue` factory that returned nothing |
| `takes a class that is not registered` | A function over a class that is neither registered nor in this batch |
| `is already registered for a different type` | A name already used by another C++ type |
| `is declared as both a method and a property` | One member name used as two kinds of member |
| `is declared more than once as a property` | A repeated property, field or constant |
| `is already bound to a value that is not a table` | A namespace over a global that is not a table |
| `declares base 'X', which is not registered before it` | A base class that does not exist yet |
| `declares 'X' as its base, but that class is a different type` | `BaseOf<B>` and the name disagree |
| `which is declared later in the same commit` | A base in the same batch, after the derived class |
| `registration failed: ...` | A Luau error during linking: read-only globals (after `State::Sandbox()`), or out of memory |
| `the state is not ready`, `the state is gone`, `registry is not attached` | The registry has no live state |
| `the state's bindings are locked`, `the module loader is locked` | `LockConfiguration` was called, as a `StatePool` does |
| `a module resolver needs both Resolve and Load` | `SetModuleResolver` with an empty function |

Everything before `registration failed` is found by checking the batch, before the VM or the record of registrations changes. `registration failed` happens after writing started, and is rolled back: the VM tables, the symbol list, the overload sets and any classes the batch created are put back, and what the attempt made is collected.

## Running scripts

| Cause | Category | Message |
| --- | --- | --- |
| Source does not compile | `Compile` | Luau's syntax error |
| A file `ExecuteFile` cannot read | `Compile` | `cannot read '<path>'` |
| A script `error(...)` or a runtime fault | `Runtime` | The message, with `chunk:line:` |
| A function throws | `Runtime` | `Name: what()` |
| `RequestInterrupt` | `Interrupted` | The reason given |
| The instruction budget | `Interrupted` | `instruction budget exhausted` |
| A task budget | `Interrupted` | `task instruction budget exhausted`, `task memory budget exhausted` or `task time budget exhausted` |
| A memory budget with no category free | `Runtime` | `a memory budget needs a memory category, and all 255 are taken` |
| Out of memory | `Runtime` | `not enough memory` |
| A state that is not ready | `Runtime` | `the state is not ready` |
| `Chunk::Call` on a chunk that did not compile | `Compile` | The compile error, kept from `Load` |
| `Chunk::Call` after the state was destroyed | `Runtime` | `the owning state is gone` |
| `wait` where nothing can yield | `Runtime` | `Name: cannot wait here, ...` |
| An instance whose borrow ended | `Runtime` | `the instance is no longer available` |
| An instance of an unregistered class passed in | `Runtime` | `an instance of a class that is not registered cannot be passed to Lua` |

## Tasks and promises

| Cause | Category | Message |
| --- | --- | --- |
| A promise rejected while the script waited | `Runtime` | The rejection, with the `chunk:line:` of the call that waited |
| A promise already rejected when returned | `Runtime` | `Name: ` and the rejection |
| A pending promise whose every copy was dropped | `Runtime` | `the promise was abandoned` |
| A promise waited on by a second state | `Runtime` | `Name: the promise is awaited in another state` |
| `Await` of an empty handle, or one from another state | `Runtime` | `the task handle is empty`, `the task belongs to another state` |
| `Await` from inside the task itself | `Runtime` | `a task cannot await itself` |
| A task cancelled, or dropped unfinished (`TaskHandle::Error`) | `Runtime` | `the task ended without finishing` |

## Modules

| Cause | Category | Message |
| --- | --- | --- |
| A module the loader does not have | `Runtime` | `module 'x' was not found` |
| A name a resolver cannot resolve | `Runtime` | `module './x' was not found from 'ui/menu'` |
| A module that requires itself | `Runtime` | `module 'a' requires itself` |
| A module that returns nothing, `nil` or several values | `Runtime` | `module 'x' must return exactly one value` |
| `ReloadModule` of a module not loaded | `Runtime` | `module 'x' is not loaded` |
| `ReloadModule` before any loader is set | `Runtime` | `no module is loaded: SetModuleLoader installs require` |

## Serialization

| Cause | Message |
| --- | --- |
| A table that contains itself | `cannot serialize a table that contains itself` |
| A function, a thread or a foreign userdata | `cannot serialize a function` (and so on) |
| An instance the options cannot encode or decode | `cannot serialize an instance of X`, `cannot deserialize an instance of X` |
| Tables nested past `MaxDepth` | `tables nest too deeply to serialize` |
| Data that is not luna's, or from another format version | `the data is not serialized by luna`, `the data is from another version of the format` |
| Data cut short or with bytes left over | `the data ends early`, `the data has bytes after its value` |
| JSON that does not parse | What is wrong, and the offset |
| NaN or infinity written as JSON | `JSON has no form for an infinite or NaN number` |

## Failures nobody is waiting for

A task that `Spawn`, `Tick` or `Execute` ran for someone else cannot return its failure. `StateOptions::OnTaskError` receives it as a `TaskFailure`, with the task handle and the `ErrorDiagnostic`. See [Tasks and scheduling](tasks-and-scheduling.md#failures-in-background-tasks).

## Exceptions

A C++ exception thrown by a registered function becomes a Luau error, so a script can catch it with `pcall`. An exception thrown by a `Signal` host handler, or an error in a script handler, is counted in the `FireReport` and does not stop the other handlers. An exception thrown by `OnTaskError`, `OnDone`, `OnRelease` or a debugger's pause handler is swallowed.

---

[← Previous: Resource budgets](resource-budgets.md) · [Documentation index](README.md) · [Next: Serialization →](serialization.md)
