# Modules

`require` lets one script load another. luna only installs it once the host says where modules come from. This page covers module loaders, `DirectoryLoader`, the rules `require` follows, and how the host lists and forgets modules. Resolving relative names is covered in [Module resolvers](module-resolvers.md), and running a module again in [Hot reloading](hot-reloading.md).

```cpp
state.SetModuleLoader(luna::DirectoryLoader("scripts"));
```

```lua
local menu = require("ui/menu")   -- scripts/ui/menu.luau
menu.open()
```

## Loaders

A loader turns a module name into source, or returns nothing when there is no such module:

```cpp
using ModuleLoader =
    std::function<std::optional<std::string>(std::string_view name)>;
```

```cpp
state.SetModuleLoader([](std::string_view name) -> std::optional<std::string> {
  if (name == "config")
    return "return { volume = 0.5 }";
  return std::nullopt;
});
```

Any callable with that shape works, so modules can come from files, an archive, a map in memory or the network. An exception the loader throws becomes the script's error.

| Call | What it does |
| --- | --- |
| `SetModuleLoader(loader)` | Installs the global `require`, reading modules through `loader` |
| `SetModuleResolver(resolver)` | Installs `require` with names resolved to keys first; see [Module resolvers](module-resolvers.md) |
| `UnloadModule(name)` | Forgets a loaded module, so the next `require` runs it again. False if it was not loaded. Code that already holds its value keeps it. |
| `LoadedModules()` | The modules `require` has loaded, in name order |
| `ReloadModule(name[, mode])` | Runs a loaded module again; see [Hot reloading](hot-reloading.md) |
| `luna::DirectoryLoader(root[, maxBytes])` | A loader that reads files under `root`; 8 MiB file-size limit by default |

Cancelling a task while it is loading a module releases its loading claim, so another task can require the module again. Set `StateOptions::MaxModuleSourceBytes` to reject oversized sources from any loader, or `MaxLoadedModules` to limit distinct cached modules. Both default to unlimited.

Calling `SetModuleLoader` again replaces the loader and keeps the modules already loaded. `require` also shows up in `Symbols()` and the generated definitions.

## DirectoryLoader

`DirectoryLoader(root)` tries, in order:

1. `root/<name>.luau`
2. `root/<name>.lua`
3. `root/<name>/init.luau`

A leading `./` is ignored. An absolute path, a backslash, a `:` or a `..` segment finds nothing. The resolved file must also be inside the canonical root, so links to files outside it are refused. The directory must not be writable by untrusted code while modules are being loaded.

Names are passed to the loader exactly as written, so `require("./util")` means the same module from every file. For names relative to the requiring module, use a resolver.

## How require behaves

- A module runs once. Every later `require` of the same name returns the value it returned, so modules can share state.
- The module body runs in the task of the first script that requires it, so it may wait. A second task that requires it meanwhile waits for the body to finish and gets the same value.
- A module must return exactly one value that is not `nil`. Anything else fails with `module 'x' must return exactly one value`.
- A module that requires itself, directly or through others, fails with `module 'a' requires itself`.
- A missing module fails with `module 'x' was not found`.
- A module's own errors name it: a compile or runtime error in `ui/menu` reads `ui/menu:4: ...`.
- The module's chunk name is its name, so tracebacks, the debugger and the profiler show it.

## Modules and sandboxing

`require` is written into the globals the way any registration is. With `StateOptions::Sandbox` on, `SetModuleLoader` unlocks the globals for the write and locks them again. After `State::Sandbox()`, call `SetModuleLoader` before sandboxing. A state whose configuration is locked (`LockConfiguration`, or a [`StatePool`](state-pooling.md)) refuses a new loader with `the module loader is locked`.

## Security

`require` only exists once the host installs it, and it only finds what the loader returns. `DirectoryLoader` and `DirectoryResolver` both refuse names that would leave their root.

---

[← Previous: Reading and calling from the host](reading-and-calling-from-the-host.md) · [Documentation index](README.md) · [Next: Module resolvers →](module-resolvers.md)
