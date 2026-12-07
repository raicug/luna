# Debugging

A state can carry a debugger: breakpoints by chunk name and line, stepping in, over and out, the stack, locals and upvalues of a paused script, and expressions evaluated where it stopped. It is built on Luau's own debug support (`lua_breakpoint`, the `debugbreak` and `debugstep` callbacks, single-step mode). This page covers attaching, breakpoints, the pause handler, stepping, pausing from another thread, and what it costs.

```cpp
luna::Debugger debug = state.Debug();
debug.SetBreakpoint("boot.luau", 12);
debug.SetPauseHandler([](luna::PausedScript &script) {
  std::printf("paused at %s:%d\n", script.Chunk().c_str(), script.Line());
  for (const luna::DebugVariable &local : script.Locals())
    std::printf("  %s = %s\n", local.Name.c_str(), local.Value.c_str());
  return luna::ResumeAction::StepOver;
});
state.Execute(source, "boot.luau");
```

`#include <luna/debug.hpp>`, or `<luna/luna.hpp>`.

## Attaching

`state.Debug()` makes the state's debugger on first use and returns a `Debugger` handle. Copies of the handle share one debugger, and a handle does nothing once its state is gone.

The debugger keeps track of every chunk loaded while it exists: by `Execute`, `Spawn`, `Load`, `ExecuteFile`, and modules `require` loads. Attach before loading the scripts you want to stop in. A chunk loaded earlier cannot take breakpoints, and its locals and upvalues have no names, because while a debugger is attached chunks are compiled with Luau's debug level 2, which keeps them. Without a debugger, Luau's default level stands.

| Call | What it does |
| --- | --- |
| `IsValid()` | Whether the debugger exists and its state is alive |
| `SetBreakpoint(chunk, line[, condition])` | Pauses at `line` of every chunk named `chunk`, loaded already or later. Returns the breakpoint's id. |
| `RemoveBreakpoint(id)` | Removes one |
| `EnableBreakpoint(id, on)` | Turns one off or back on |
| `ClearBreakpoints()` | Removes them all |
| `Breakpoints()` | Every breakpoint, as `Breakpoint`s |
| `SetPauseHandler(handler)` | Sets the function called at every pause |
| `RequestPause()` | Pauses the running script at its next safepoint. Safe from any thread. |
| `Detach()` | Removes every breakpoint (restoring the bytecode), the handler and the hooks, and stops tracking chunks. A later `State::Debug()` starts again. |

## Breakpoints

A chunk's name is the one given to `Execute`, `Load`, `Spawn` or the module loader: `"boot.luau"`, `"ui/menu"`, or `"luna"` for a chunk with no name.

| `Breakpoint` field | Meaning |
| --- | --- |
| `Id` | Its id |
| `Chunk` | The chunk name |
| `Line` | The line asked for |
| `ResolvedLine` | The line it took effect on: the first line at or after `Line` with code. 0 until a chunk with that name loads, -1 when the chunk has no code there. |
| `Condition` | A Luau expression evaluated in the paused frame. The breakpoint pauses only when it is true. Empty for always. |
| `Enabled` | Whether it is on |
| `Hits` | How many pauses it caused |

A condition that fails to compile or raises an error pauses too, so a mistake in it is noticed.

## The pause handler

```cpp
using PauseHandler = std::function<luna::ResumeAction(luna::PausedScript &)>;
```

The handler runs at every pause, on the state's thread, inside the paused script. It can inspect the script and block for as long as it likes, waiting for an editor's next command for example. It must not run scripts on the state. Without a handler, a pause continues at once. An exception from the handler continues the script.

| `PausedScript` call | What it does |
| --- | --- |
| `Reason()` | `Breakpoint`, `Step` or `Pause` |
| `BreakpointId()` | The breakpoint that was reached, or 0 |
| `Task()` | The paused task's handle, or 0 when the paused code is not a task (a delegate the host invoked) |
| `Chunk()`, `Line()` | Where the paused function is |
| `Frames()` | The stack, as `StackFrame`s. Level 0 is the paused function, 1 its caller, and so on. |
| `Locals([level])` | The locals in scope in the frame at `level`, as `DebugVariable`s |
| `Upvalues([level])` | The upvalues of the function at `level` |
| `Evaluate(expression[, level])` | Runs an expression where that frame is paused |

A `PausedScript` is only valid inside the handler.

| `StackFrame` field | Meaning |
| --- | --- |
| `Level` | 0 for the paused function, 1 for its caller |
| `Function` | The function's name, or `<anonymous>` |
| `Chunk` | Its chunk, or `[C]` for a native function |
| `Line`, `LineDefined` | The line running now and the line the function starts on; 0 for a native function |
| `Native` | Whether it is a native function |

| `DebugVariable` field | Meaning |
| --- | --- |
| `Name` | The variable's name |
| `Type` | Its type as `typeof` reports it, a class's type name for an instance |
| `Value` | A number or boolean as written, a string in quotes, anything else as its type and address |

Making a `DebugVariable` runs no metamethod, so reading variables cannot run script code.

`Evaluate` sees the frame's locals and upvalues, then its globals. It turns each result into text with `tostring` and joins them with `", "`. It returns an `Outcome<std::string>` that carries the error when the expression fails. Text that is not an expression runs as a statement, and an assignment there sets a global, not the frame's local. Breakpoints are not hit while it runs.

## Stepping

The handler's return value says what the script does next:

| `ResumeAction` | Pauses next |
| --- | --- |
| `Continue` | At the next breakpoint or pause request |
| `StepIn` | At the next line, in this function or one it calls |
| `StepOver` | At the next line of this function, or of its caller once it returns |
| `StepOut` | Once this function has returned to its caller |

Stepping follows the thread that paused, across waits: a task that steps over `task.wait(1)` pauses on the next line when the scheduler resumes it. A coroutine the stepped thread resumes runs in single-step mode too but does not pause; step over the resume.

Luau reads a thread's single-step flag when the interpreter is entered, so turning it on inside a hook has no effect until the next entry. When the paused thread is the running task's own coroutine, the debugger breaks out of the interpreter (`lua_break`) and the scheduler resumes the task at once, at the same instruction, now single-stepping. `Continue` does the same the other way. Code the host called directly (`Delegate::Invoke`, `State::Call`) and metamethods cannot be broken out of, so there stepping starts the next time that thread enters the interpreter.

## Pausing a running script

```cpp
debug.RequestPause();   // safe from any thread
```

The running script pauses at its next safepoint with `PauseReason::Pause`, the same way a `RequestInterrupt` would stop it. The request installs the interrupt hook, which is removed once the request is served unless something else needs it.

## What it costs

- No debugger: nothing. The hooks are not installed and chunks compile as before.
- Attached and not paused: nothing measurable on a running script. A breakpoint patches one instruction in the chunks it names, and the rest of the code runs unchanged. Loading a chunk costs one more table write.
- Stepping: the stepping thread runs in Luau's single-step interpreter, with a callback per instruction, until a pause returns `Continue`.

---

[← Previous: Statistics and profiling](statistics-and-profiling.md) · [Documentation index](README.md) · [Next: Performance →](performance.md)
