# Hot reloading

A module can be run again while the program runs, so an edit to a script file takes effect without restarting the host. This page covers reloading a module, what happens to code that already holds the old value, and watching files for changes. It builds on [Modules](modules.md): `SetModuleLoader` or `SetModuleResolver` must have been called first.

```cpp
luna::ModuleWatcher watcher("scripts");
state.SetModuleLoader(watcher.Loader());

// once a frame, or when the file system says something changed:
for (const std::string &name : watcher.Changed())
  if (const luna::ExecutionResult result = state.ReloadModule(name); !result)
    std::cerr << result << '\n';   // the module keeps its old value
```

## Reloading a module

| Call | What it does |
| --- | --- |
| `ReloadModule(name[, mode])` | Asks the loader for the module's source again, runs it, and updates what `require` returns |
| `UnloadModule(name)` | Forgets the module, so the next `require` runs it again |
| `LoadedModules()` | The modules `require` has loaded, in name order |

`ReloadModule` runs the module as a task of its own and drives it like `Execute`, so a module that waits still finishes, and the clock moves forward. While it runs, `require` of that module still returns the old value.

A reload that fails changes nothing: the module keeps its old value and the result says why. It fails when the module is gone, does not compile, raises an error, or does not return exactly one value. Reloading a module that was never loaded fails with `module 'x' is not loaded`, and reloading before any loader is set fails too.

With a [resolver](module-resolvers.md), modules go by their keys, and `ReloadModule`, `UnloadModule` and `LoadedModules` use the keys.

## What happens to the old value

Scripts that already called `require` hold the old value. `ReloadMode` decides what they see:

| Mode | A module that returned a table | Any other value |
| --- | --- | --- |
| `Patch`, the default | The same table is kept and its fields replaced: every key of the new table is copied in, keys the new module dropped are removed, and its metatable becomes the new one's. Code holding the table sees the new functions. | Replaced, as with `Replace` |
| `Replace` | Later `require`s return the new table. Code holding the old one keeps it. | Later `require`s return the new value. Code holding the old one keeps it. |

Under `Patch`, for code that already ran:

- `local menu = require("ui/menu")` followed by `menu.open()` calls the new `open`.
- `local open = require("ui/menu").open` keeps the old function, because the script copied it out of the table.
- The module's own top-level locals (`local count = 0`) start fresh in the new run. Old functions still see the old locals and new functions see the new ones. Keep state that must survive a reload in the returned table, or in a module that is not reloaded.
- The patch is shallow. A nested table is replaced by the new one, not merged.
- A frozen table (`table.freeze`) cannot be patched, so it is replaced instead.

## Watching files

`luna::ModuleWatcher` reads modules from a folder like `DirectoryLoader`, remembers which file each module came from and when it was written, and reports the modules whose file has changed since:

| Call | What it does |
| --- | --- |
| `ModuleWatcher(root)` | A watcher over the files under `root` |
| `Loader()` | A loader for `SetModuleLoader` that records what it loads |
| `Resolver([aliases])` | A `DirectoryResolver` for `SetModuleResolver` that records what it loads |
| `Changed()` | The loaded modules whose file has been written since it was loaded, in name order |

Loading a module again, a reload included, records the file's new time, so each change is reported once. A reload that fails is not reported again until the file changes again. Copies of a watcher share what they remember.

`Changed()` reads each recorded file's time, so call it once a frame or less, or when your platform's file notifications fire. Any other source of modules can do the same as the watcher: keep a record of versions and call `ReloadModule` for the names that changed.

## What it costs

Nothing until used. `require` of a loaded module is a cache read whether or not anything was ever reloaded.

---

[← Previous: Module resolvers](module-resolvers.md) · [Documentation index](README.md) · [Next: State pooling →](state-pooling.md)
