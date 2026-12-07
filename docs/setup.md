# Setup

Luna is a static library built with CMake. It needs Luau, which it fetches for you or takes from a copy you already have.

## Requirements

| Requirement | Version |
| --- | --- |
| CMake | 3.20 or newer |
| Compiler | A C++20 compiler. CI tests MSVC (Visual Studio 2022) on Windows, and GCC and Clang on Linux. macOS is not tested. |
| Git | Needed by the first configure, unless you point at a local Luau tree |
| Network | The first configure fetches Luau `0.730`, unless you point at a local tree |

## Add Luna with FetchContent

```cmake
include(FetchContent)

FetchContent_Declare(
  luna
  GIT_REPOSITORY https://github.com/raicug/luna.git
  GIT_TAG v0.5.0        # a release tag; see the Releases page for the newest
  GIT_SHALLOW TRUE
)
set(LUNA_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(LUNA_BUILD_DEMO OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(luna)

target_link_libraries(my_app PRIVATE luna::luna)
```

Pin a release tag rather than `main`: a release is a version CI has built and tested on every supported compiler, and `main` can change under you between configures. Luna fetches Luau itself during the same configure, so this is the only dependency you declare.

To skip building luna at all, download a release archive instead and use the bundled library described in [One library and one include directory](#one-library-and-one-include-directory).

## Add Luna from a local copy

```cmake
add_subdirectory(external/luna)
target_link_libraries(my_app PRIVATE luna::luna)
```

Link your target to `luna::luna` and nothing else. The Luau include directories reach you through the `luna` target as `SYSTEM` includes, so Luna's own headers can compile, while your code never names a Luau type.

## Build options

| Option | Default | Effect |
| --- | --- | --- |
| `LUNA_BUILD_TESTING` | `ON` | Builds `luna_tests` and `luna_boundary` and registers them with CTest |
| `LUNA_BUILD_APP` | `ON` | Builds `LunaApp`, the smoke consumer |
| `LUNA_BUILD_BENCH` | `ON` | Builds `LunaBench`, the performance gates |
| `LUNA_BUILD_DEMO` | `ON` on Windows, `OFF` elsewhere | Builds `LunaDemo` and `LunaDemoSelfTest`; needs Dear ImGui |
| `LUNA_LUAU_VERSION` | `0.730` | The Luau tag to fetch |
| `LUNA_LUAU_SOURCE` | empty | An existing Luau source tree to use instead of fetching |
| `LUNA_IMGUI_SOURCE` | empty | An existing Dear ImGui checkout, to build the demo offline |

## Building offline

Point the build at trees you already have:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DLUNA_LUAU_SOURCE="C:/deps/luau" `
  -DLUNA_IMGUI_SOURCE="C:/deps/imgui"
```

`LUNA_LUAU_SOURCE` must contain Luau's own `CMakeLists.txt`. The value is stored in the build directory's `CMakeCache.txt`, so it outlives the checkout it points at: if that tree moves or is deleted, configure stops and says so. Pass `-DLUNA_LUAU_SOURCE=` (empty) to go back to fetching Luau, or point it at the new location. `LUNA_IMGUI_SOURCE` works the same way. Luna builds it as a subdirectory, with its CLI, tests and web targets switched off, and requires `Luau.VM` and `Luau.Compiler` to be static libraries.

## What you get

| Target | Kind | Purpose |
| --- | --- | --- |
| `luna` / `luna::luna` | static library | The library |
| `luna_tests` | executable | Behavioural tests |
| `luna_boundary` | executable | Compiles every public header on its own |
| `LunaApp` | executable | Smallest complete consumer |
| `LunaBench` | executable | Benchmarks with pass/fail gates |
| `LunaDemo` | Win32 executable | Interactive ImGui host |
| `LunaDemoSelfTest` | executable | The demo's harness with no window, run by CTest |

## Installing and sanitizers

`cmake --install build` installs the library, headers and a `luna` package. Luau is not installed with it: add Luau to your build first (`FetchContent_MakeAvailable` or `add_subdirectory`) so `Luau.VM` and `Luau.Compiler` exist, then `find_package(luna REQUIRED)` and link `luna::luna`. `tests/package` is a working example and CI builds it. Set `-DLUNA_INSTALL=OFF` to skip the install rules.

`-DLUNA_SANITIZE=address,undefined` (or `thread`) instruments the whole build on GCC and Clang. MSVC accepts `address` only. The benchmark test is not registered under a sanitizer.

`-DLUNA_ENABLE_LTO=ON` builds luna and Luau with link-time optimisation in non-Debug configurations, which lets the compiler inline Luau's API into luna's call paths: a bound method call drops from about 61 ns to 43 ns. It is off by default because an archive built this way only links with the same compiler that made it. Use it when luna is built from source as part of your program, not for a library you hand to other builds.

## One library and one include directory

`LUNA_BUNDLE_LUAU` (on by default) also produces `luna_bundled.lib` (`libluna_bundled.a` elsewhere): luna and the Luau libraries it needs merged into a single static library. `cmake --install` puts it in `lib/` and the three Luau headers luna's headers include (`lua.h`, `lualib.h`, `luaconf.h`) beside luna's in `include/`. A project then needs no Luau checkout and no CMake package:

```powershell
cl /std:c++20 /EHsc /MD /I<prefix>\include main.cpp /link <prefix>\lib\luna_bundled.lib
```

The release archives are laid out this way. Build the library in the same configuration as your program (Release with `/MD`, for example), since a static library carries its runtime choice with it.

---

[← Documentation index](README.md) · [Next: Getting started →](getting-started.md)
