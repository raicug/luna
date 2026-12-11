# Setup

luna is a static library built with CMake. It needs Luau, which the build fetches for you or takes from a copy you already have. This page covers adding luna to a project, the build options, and the ways to ship it.

## Requirements

| Requirement | Version |
| --- | --- |
| CMake | 3.20 or newer |
| Compiler | C++20. CI is configured for MSVC on Windows, GCC and Clang on Linux, and Clang on macOS. |
| Git and network | Needed the first time you configure, to fetch Luau `0.730`. Not needed if you point the build at a local Luau tree. |

## Adding luna with FetchContent

```cmake
include(FetchContent)

FetchContent_Declare(
  luna
  GIT_REPOSITORY https://github.com/raicug/luna.git
  GIT_TAG v0.5.0
  GIT_SHALLOW TRUE
)
set(LUNA_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_DEMO OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(luna)

target_link_libraries(my_app PRIVATE luna::luna)
```

Pin a release tag rather than `main`. A release has been built and tested on every supported compiler; `main` can change between two configures. luna fetches Luau during the same configure, so luna is the only dependency you declare.

## Adding luna from a local copy

```cmake
add_subdirectory(external/luna)
target_link_libraries(my_app PRIVATE luna::luna)
```

Link to `luna::luna` and nothing else. Luau's include directories come through the `luna` target as `SYSTEM` includes. luna's headers need them, but your code never has to name a Luau type.

## Build options

The development targets and bundled archive default to off when luna is added as a subproject. The following defaults apply to a standalone build.

| Option | Default | Meaning |
| --- | --- | --- |
| `LUNA_BUILD_TESTING` | `ON` | Builds `luna_tests` and `luna_boundary` and registers them with CTest |
| `LUNA_BUILD_APP` | `ON` | Builds `LunaApp`, the smallest example program |
| `LUNA_BUILD_BENCH` | `ON` | Builds `LunaBench`, the benchmarks |
| `LUNA_BUILD_FUZZ` | `OFF` | Builds an optional libFuzzer target with Clang, or a standalone deterministic smoke test with other compilers |
| `LUNA_BUILD_DEMO` | `ON` on Windows, `OFF` elsewhere | Builds `LunaDemo` and `LunaDemoSelfTest`. Needs Dear ImGui. |
| `LUNA_LUAU_VERSION` | `0.730` | The Luau tag to fetch |
| `LUNA_LUAU_SOURCE` | empty | A Luau source tree to use instead of fetching one |
| `LUNA_IMGUI_SOURCE` | empty | A Dear ImGui checkout, to build the demo offline |
| `LUNA_INSTALL` | `ON` when luna is the top-level project | Adds the install rules |
| `LUNA_BUNDLE_LUAU` | `ON` | Also builds `luna_bundled`, luna and Luau in one static library |
| `LUNA_ENABLE_LTO` | `OFF` | Link-time optimisation for luna and Luau, outside Debug |
| `LUNA_SANITIZE` | empty | `address`, `undefined` or `thread` |

## Building offline

Point the build at trees you already have:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DLUNA_LUAU_SOURCE="C:/deps/luau" `
  -DLUNA_IMGUI_SOURCE="C:/deps/imgui"
```

`LUNA_LUAU_SOURCE` must hold Luau's own `CMakeLists.txt`. luna adds it as a subdirectory with Luau's CLI, tests and web targets turned off, and needs `Luau.VM` and `Luau.Compiler` to be static libraries.

The path is saved in the build directory's `CMakeCache.txt`. If the tree moves or is deleted, configure stops and says so. Pass `-DLUNA_LUAU_SOURCE=` with no value to go back to fetching. `LUNA_IMGUI_SOURCE` works the same way.

## Targets

| Target | Kind | Purpose |
| --- | --- | --- |
| `luna`, alias `luna::luna` | static library | The library |
| `luna_bundled` | static library | luna and Luau merged, for programs built without CMake |
| `luna_tests` | executable | The behaviour tests |
| `luna_hardening` | executable | Resource limit, conversion, reentrancy and fairness regression checks |
| `luna_fuzz` | executable (optional) | Binary, JSON and value-conversion fuzzing |
| `luna_boundary` | executable | Compiles every public header on its own |
| `LunaApp` | executable | The smallest complete program |
| `LunaBench` | executable | Benchmarks with pass and fail limits |
| `LunaDemo` | Windows executable | An interactive ImGui host |
| `LunaDemoSelfTest` | executable | The demo's harness without a window, run by CTest |

## Fuzzing and performance regression checks

`-DLUNA_BUILD_FUZZ=ON` adds `luna_fuzz`. On GCC or MSVC, CTest runs 2,048 deterministic malformed-input cases. On Clang (outside MSVC) the target uses libFuzzer and can be run with `./build/luna_fuzz -max_total_time=60`. This adds no runtime dependency to luna.

Release benchmarks write `build/bench-results.json`. Record a machine-specific baseline with `python tools/perf_snapshot.py --results build/bench-results.json --binary build/LunaBench --record bench/baseline.json` (use `LunaBench.exe` on Windows). Add `--baseline bench/baseline.json` to compare later builds, or `--strict` to fail on large regressions on the same platform. CI records benchmark results, executable size and measured build time without failing on machine-to-machine timing differences.

## Installing

`cmake --install build` installs the library, the headers and a CMake package named `luna`. Luau is not installed with it. To use the package, add Luau to your build first (with `FetchContent_MakeAvailable` or `add_subdirectory`) so that `Luau.VM` and `Luau.Compiler` exist, then call `find_package(luna REQUIRED)` and link `luna::luna`. `tests/package` is a working example, and CI builds it.

## One library and one include directory

With `LUNA_BUNDLE_LUAU` on (the default), the build also makes `luna_bundled.lib` (`libluna_bundled.a` on Linux): luna and the Luau libraries it uses, merged. `cmake --install` puts it in `lib/`, and puts the three Luau headers that luna's headers include (`lua.h`, `lualib.h`, `luaconf.h`) next to luna's in `include/`. A program can then be built with no Luau checkout and no CMake:

```powershell
cl /std:c++20 /EHsc /MD /I<prefix>\include main.cpp /link <prefix>\lib\luna_bundled.lib
```

The release archives are laid out this way. Build the library in the same configuration as your program (Release with `/MD`, for example), because a static library carries its runtime library choice with it.

## Sanitizers and link-time optimisation

`-DLUNA_SANITIZE=address,undefined` or `-DLUNA_SANITIZE=thread` instruments the whole build with GCC or Clang. MSVC supports `address` only. Under a sanitizer the benchmark is not registered with CTest.

`-DLUNA_ENABLE_LTO=ON` lets the compiler inline Luau's API into luna's call paths. A bound method call drops from about 56 ns to 43 ns. It is off by default because a library built this way only links with the compiler that built it. Use it when luna is built from source as part of your program, not for a library you hand to other builds.

---

[← Documentation index](README.md) · [Next: Getting started →](getting-started.md)
