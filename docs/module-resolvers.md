# Module resolvers

A plain [module loader](modules.md) receives the name a script passes to `require` exactly as written, so `require("./util")` means the same module from every file. A resolver turns the name into a key first: the module's canonical name, worked out from the module that asked. Relative names work, two spellings of one module share it, and aliases can name folders. This page covers resolvers, the ones luna provides, and how they run.

```cpp
state.SetModuleResolver(luna::DirectoryResolver("scripts", {{"shared", "lib/shared"}}));
```

```lua
-- scripts/ui/menu.luau
local button = require("./button")   -- the key is ui/button
local log = require("@shared/log")    -- lib/shared/log
local config = require("config")      -- config
```

## Writing a resolver

```cpp
struct ModuleResolver {
  std::function<std::optional<std::string>(std::string_view Name,
                                           std::string_view From)> Resolve;
  std::function<std::optional<std::string>(std::string_view Key)> Load;
};
```

| Field | Meaning |
| --- | --- |
| `Resolve` | Maps a name, asked from the chunk named `From`, to a key. Returns nothing when there is no such module. `From` is the requiring module's key, or a script's chunk name (`"luna"` for an unnamed one). |
| `Load` | Returns a key's source, or nothing |

Both are required. An exception either throws becomes the script's error.

The key is what the module is called everywhere: the `require` cache, `LoadedModules()`, `ReloadModule`, `UnloadModule`, `ModuleWatcher::Changed()`, error messages, and the module's chunk name, so tracebacks, the debugger and the profiler show `ui/button`. Relative imports use the complete chunk source name, even when Luau abbreviates it for debugging.

## Resolvers luna provides

| Call | What it resolves |
| --- | --- |
| `DirectoryResolver(root[, aliases[, maxBytes]])` | Files under `root`; 8 MiB source limit by default, configurable (0 means unlimited) |
| `MapResolver(sources)` | Sources held in memory, keyed by name, with names resolved as `DirectoryResolver` does |
| `ChainResolvers({...})` | Asks each resolver in turn. The resolver that claims a key also loads it; a key claimed by different resolvers is refused as ambiguous. |
| `ModuleWatcher::Resolver([aliases])` | A `DirectoryResolver` whose loads the watcher records, for [hot reloading](hot-reloading.md#watching-files). The watcher's constructor accepts the same optional source byte limit. |

### DirectoryResolver

| A script writes | It means |
| --- | --- |
| `"./sibling"`, `"../parent/thing"` | Relative to the requiring module. A module loaded from `init.luau` counts as its folder. |
| `"@name/rest"` | Under `aliases["name"]`, a path inside `root` |
| `"ui/menu"` | Under `root` |

A key is the module's path under `root` without its extension. It names `root/<key>.luau`, `root/<key>.lua` or `root/<key>/init.luau`, tried in that order. Names that would leave `root` resolve to nothing, as do backslashes, `:` and absolute paths. A relative name asked from a top-level script resolves against `root`.

A name that resolves to nothing fails with the name and who asked:

```text
module './nope' was not found from 'ui/menu'
```

## How it runs

With a resolver installed, the global `require` is a second version that resolves the name before it looks in the cache. It remembers what each name asked from each chunk resolved to, so a `require` that hits the cache does not call the resolver again. Without a resolver, `require` is the plain version `SetModuleLoader` installs.

`SetModuleResolver` and `SetModuleLoader` replace each other and keep the modules already loaded. A script that kept the old `require` in a local keeps using that one.

## What it costs

A state that never sets a resolver pays nothing: its `require` is the plain one. Through a resolver, a `require` that hits the cache costs about 220 ns, against 70 ns for the plain `require`, for one more Luau call and a lookup of the remembered key.

---

[← Previous: Modules](modules.md) · [Documentation index](README.md) · [Next: Hot reloading →](hot-reloading.md)
