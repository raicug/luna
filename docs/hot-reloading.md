# Hot reloading

A module can be run again while the program runs, so an edit to a script file takes effect without restarting the host. This builds on `require` (see [Tasks and scheduling](tasks-and-scheduling.md#modules)): `SetModuleLoader` must have been called first.

## Reloading a module

```cpp
const luna::ExecutionResult result = state.ReloadModule("ui/menu");
if (!result)
  std::cerr << result << '\n';   // the module keeps its old value
```

`ReloadModule(name, mode)` asks the loader for the module's source again, runs its body, and updates what `require` returns. It runs the body as a task of its own and drives it like `Execute`, so a body that waits still finishes, moving the clock forward. While the body runs, `require` of that module still returns the old value.

A reload that fails (the module is gone, does not compile, raises an error, or returns nothing) changes nothing: the module keeps its old value and the result says why. Reloading a module that was never loaded is an error.

## What happens to the old value

Scripts that already called `require` hold the old value. `ReloadMode` decides what they see:

| Mode | A module that returned a table | Anything else |
| --- | --- | --- |
| `Patch` (the default) | The **same table** is kept and its fields replaced: every key of the new table is copied in, keys the new body dropped are removed, and its metatable becomes the new one's. Code holding the table sees the new functions. | Replaced, as with `Replace` |
| `Replace` | Later `require`s return the new table; code holding the old one keeps it | Later `require`s return the new value; holders keep the old one |

The rule for state a script already captured, under `Patch`:

- `local menu = require("ui/menu")` then `menu.open()`: calls the **new** `open`.
- `local open = require("ui/menu").open`: keeps the **old** function, because the script copied it out of the table.
- The module's own locals (`local count = 0` at the top of the file) are **fresh** in the new body. The old functions still see the old locals; the new functions see the new ones. Keep state that must survive a reload in the table itself, or in a module that is not reloaded.
- The patch is shallow: a nested table is replaced by the new body's, not merged.
- A frozen table (`table.freeze`) cannot be patched, so it is replaced instead.

## Unloading and listing

| Call | Meaning |
| --- | --- |
| `UnloadModule(name)` | Forgets the module, so the next `require` runs it again. False if it was not loaded. Holders keep what they have. |
| `LoadedModules()` | The names `require` has loaded, sorted |

## Watching files

`luna::ModuleWatcher` is a `DirectoryLoader` that remembers which file each module came from and when it was written, and reports the modules whose file has changed since:

```cpp
luna::ModuleWatcher watcher("scripts");
state.SetModuleLoader(watcher.Loader());

// once a frame, or on a file-system notification:
for (const std::string &name : watcher.Changed())
  (void)state.ReloadModule(name);
```

It resolves names exactly as `DirectoryLoader` does. Loading a module again, a reload included, records the file's new time, so a module is reported once per change. A reload that fails is not reported again until the file changes again. Copies of a watcher share what they remember.

Any other source of modules can do the same: keep its own record of versions and call `ReloadModule` for the names that changed.

With a [module resolver](module-resolvers.md), modules go by their keys: `ReloadModule`, `UnloadModule`, `LoadedModules` and `Changed()` all use them. `ModuleWatcher::Resolver()` gives a `DirectoryResolver` the watcher records.

## Costs

None until used. `require` of a loaded module is a cache read either way; the benchmark gate "require of a loaded module" holds it to the cost of the same lookup written in Luau.

---

[← Previous: Async tasks and promises](async.md) · [Documentation index](README.md) · [Next: Module resolvers →](module-resolvers.md)
