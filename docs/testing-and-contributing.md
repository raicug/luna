# Testing and contributing

This page covers running the checks, how the tests are organised, the demo, the code style, and what to keep in mind when changing luna.

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

## The checks

| CTest entry | What it runs |
| --- | --- |
| `luna_tests` | `tests/tests.cpp`: the behaviours these pages describe, through the public API |
| `luna_boundary` | `tests/boundary.cpp`: each public header compiles on its own, and a program never needs a Luau type |
| `luna_demo` | `LunaDemoSelfTest`: the demo's harness with no window and no GPU |
| `luna_bench` | `LunaBench`, in Release builds without a sanitizer. Fails when a performance limit is missed. See [Performance](performance.md). |

Run the tests in Debug as well as Release. To turn on Luau's own internal checks in Debug, add `/DLUAU_ENABLE_ASSERT=1` (or `-DLUAU_ENABLE_ASSERT=1`) to the compiler flags. CI also builds with AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer; see [Setup](setup.md#sanitizers-and-link-time-optimisation).

`tests/package` is a small project that uses an installed luna through `find_package`, so the install rules stay working.

## The test file

`tests.cpp` is a plain program. `Check(condition, "what")` records a case and prints a line only when it fails. At the end the program prints `N checks, M failures` and exits non-zero if anything failed. Output is unbuffered, so the last line printed survives a crash.

Each test is a function that usually builds a `Fixture` (one `State`) and works through one area. `main` calls them in order.

| Area | Tests |
| --- | --- |
| Functions and values | `TestFunctions`, `TestValues`, `TestContainers`, `TestValuesRoundTrip`, `TestNumbersAtTheEdge`, `TestMapNumericKeys`, `TestInspectingValues`, `TestReturnsReferencesAndMoves` |
| Overloads | `TestOverloads`, `TestOverloadsAreStrict` |
| Namespaces and enums | `TestNamespaces`, `TestAliases`, `TestEnumObjects`, `TestEnumeratorTypes`, `TestBuilderConveniences` |
| Classes | `TestClasses`, `TestExtension`, `TestOwnership`, `TestBaseClasses`, `TestIndexFallback`, `TestIteration`, `TestMethodCalls`, `TestPublicClassTrait`, `TestStrictMembers` |
| Object handles | `TestObjectHandles` |
| Tasks | `TestSuspension`, `TestSuspensionEdges`, `TestScheduler`, `TestSchedulerBookkeeping`, `TestSuspendFromMetamethod`, `TestChunks`, `TestChunkYields`, `TestChunkReturnedToScript`, `TestChunksAreReleased`, `TestNestedSchedulerEntry`, `TestFinishedTasksAreReclaimed`, `TestTaskLibrary`, `TestWakeFromAnotherThread`, `TestNamedChunks` |
| Async | `TestPromises`, `TestTaskHandles` |
| Signals and delegates | `TestSignals`, `TestSignalChangesWhileFiring`, `TestSignalWaitValues`, `TestScriptSignals`, `TestHandlerOutlivesTask`, `TestDelegateReturns`, `TestDelegateThreadReuse` |
| Host access | `TestHostAccess` |
| Modules | `TestModules`, `TestDirectoryLoader`, `TestModuleResolvers`, `TestModuleReload` |
| Pooling | `TestStatePool` |
| Limits | `TestInterrupt`, `TestInterruptWithoutBudget`, `TestLimits`, `TestSandboxOption`, `TestBindingsAreLocked`, `TestUnregisteredClassRefused`, `TestTaskBudgets` |
| Registration failures | `TestValidation`, `TestFailedCommitLeavesNothing`, `TestRegistrationNeverThrows`, `TestNameBelongsToOneType` |
| Errors | `TestDiagnostics`, `TestTaskFailuresAreReported`, `TestOutOfMemoryAtTaskCreation`, `TestResultHelpers` |
| Lifetime and threads | `TestStateLifetime`, `TestStateMovesAndGoes`, `TestSymbolsAreSafeToRead` |
| Serialization | `TestSerialization` |
| Reflection | `TestReflection`, `TestDefinitions`, `TestDiagnosticsAndDefinitions`, `TestTypedDefinitions` |
| Statistics | `TestCallStatistics`, `TestRuntimeStatistics`, `TestProfiler` |
| Debugger | `TestDebugger` |

`TestTypedDefinitions` parses the generated definitions with Luau's own parser, so a definitions change that Luau would not accept fails the tests.

When you fix a bug, add a test that fails without the fix. Several tests here are the smallest reproduction of a defect found by reading the code and confirmed by running it.

## The demo

`LunaDemo` is an interactive ImGui host with one state and one frame loop. It has an editor with sample scripts (`F5` or `Ctrl+Enter` runs), a scene of bound `Shape` objects with sliders, a scheduler panel that runs eight scripts on one thread, a halting panel that stops a runaway script, and a symbol browser. Every slider edit is posted through the VM as a property write, so the write hook fires as it does for a script. `LunaDemoSelfTest` runs the same harness without a window, so the demo is covered by CTest.

## Code style

The repository has a `.clang-format`: LLVM style, two-space indent, 80 columns, includes kept in the order written. `clang-format` is on the path with LLVM installed, or in Visual Studio's LLVM component at `...\VC\Tools\Llvm\x64\bin\clang-format.exe`:

```powershell
clang-format -i include/luna/*.hpp src/*.cpp src/*.hpp tests/*.cpp app/src/*.cpp bench/*.cpp demo/src/*.cpp demo/src/*.hpp
```

Format only the code you changed, and leave other lines as they are, so a change does not carry unrelated reformatting.

Conventions the code follows:

- Types, functions, members, parameters and locals are `PascalCase`. Compile-time constants are `kPascalCase`.
- A comment says why: a constraint, an invariant, a decision the code cannot show. It does not repeat the line below it.
- No Luau type in a public declaration, except `lua_State *` in codec templates.
- No exception crosses the VM. Catch at the boundary and raise a Luau error.
- A misuse that can be caught at compile time fails with a `static_assert` that says what to do.
- A feature that is off costs nothing on the call path. Add a benchmark that shows it.
- The checkout uses CRLF line endings (`core.autocrlf=true`).

## Making a change

1. Write the failing test first in `tests/tests.cpp`, in the area it belongs to, and call it from `main`.
2. Keep registration all or nothing. Anything that writes a VM table or the model during a commit must go through `RememberSlot` or another logged change, so a rollback can undo it.
3. Mind re-entrancy. A registered function can start a task or run source. Do not hold a reference into `Runtime::Tasks` across a resume, and reclaim entries only through `CompactTasks`.
4. Keep the boundary. Add a new public header to `tests/boundary.cpp` and `luna.hpp`.
5. Run `LunaBench` from a Release build and check that every limit is still met and the existing workloads have not moved.
6. Update these pages when a behaviour, a message or an option changes.

## Debugging a crash

A test program that stops with `0x80000003` hit a debug heap check or an assert. Because `tests.cpp` prints unbuffered, the last line shows the last case that ran. Luau's `api_check`s are on in a Debug build with `LUAU_ENABLE_ASSERT`, so pushing onto a full stack from a hook fails loudly there; call `lua_checkstack` first.

## Repository layout

```text
include/luna/     public headers
src/              private implementation
app/src/          the smallest example program
bench/            benchmarks with limits
demo/             the ImGui host and its self-test
tests/            behaviour and boundary tests, and an install check
cmake/            Luau and ImGui dependency setup
docs/             these pages
```

---

[← Previous: Architecture](architecture.md) · [Documentation index](README.md) · [Project README](../README.md)
