# Module resolvers

`SetModuleLoader` passes the name a script gives `require` to the loader exactly as written, so `require("./util")` means the same module from every file. A resolver turns the name into a **key** first, the module's canonical name, asked from the module that wants it. Relative names work, two spellings of one module share it, and aliases name folders.

```cpp
state.SetModuleResolver(luna::DirectoryResolver("scripts", {{"shared", "lib/shared"}}));
```

```lua
-- scripts/ui/menu.luau
local button = require("./button")         -- ui/button
local log = require("@shared/log")         -- lib/shared/log
local config = require("config")           -- config
```

## Resolvers

```cpp
struct ModuleResolver {
  std::function<std::optional<std::string>(std::string_view Name,
                                           std::string_view From)> Resolve;
  std::function<std::optional<std::string>(std::string_view Key)> Load;
};
```

`Resolve` maps a name, asked from the chunk named `From`, to a key, or nothing when there is no such module. `From` is the requiring module's key, or the chunk name of a script (`"luna"` for an unnamed one). `Load` gives a key's source. An exception either throws becomes the script's error.

The key is what the module goes by everywhere: the `require` cache, `LoadedModules()`, `ReloadModule`, `ModuleWatcher::Changed()`, error messages, and the module's chunk name, so tracebacks and the debugger see `ui/button`.

| Resolver | Names |
| --- | --- |
| `DirectoryResolver(root, aliases)` | Files under `root`. `"./x"` and `"../x"` are relative to the requiring module (a module from `init.luau` is its folder); `"@alias/x"` is under `aliases["alias"]`, a path in `root`; anything else is from `root`. A key is the path without its extension, and names `root/<key>.luau`, `<key>.lua` or `<key>/init.luau`. Nothing reaches outside `root`. |
| `MapResolver(sources)` | Sources in memory, by key, with names resolved the same way |
| `ChainResolvers({...})` | Each in turn: the first that resolves a name wins, and a key loads from the first that has it |
| `ModuleWatcher::Resolver(aliases)` | A `DirectoryResolver` whose loads the watcher records, for [hot reloading](hot-reloading.md) |

A name that resolves to nothing fails with `module './nope' was not found from 'ui/menu'`.

## How it runs

With a resolver installed, the global `require` is a variant that resolves the name before it reads the cache, and remembers what each name asked from each chunk resolved to. A `require` that hits the cache does not ask the resolver again. Without one, `require` is the plain function `SetModuleLoader` installs, so a state that never sets a resolver pays nothing for them.

`SetModuleResolver` and `SetModuleLoader` replace each other and keep the modules already loaded. A script that kept the old `require` in a local keeps using it.

## Costs

A `require` that hits the cache costs about 220 ns through a resolver, against 70 ns for the plain `require`: one more Luau call, and a lookup of the remembered key. The benchmark gate "require of a loaded module" holds the plain one to the cost of the same lookup written in Luau.

---

[← Previous: Hot reloading](hot-reloading.md) · [Documentation index](README.md) · [Next: Signals and delegates →](signals-and-delegates.md)
