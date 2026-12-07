# Debugging

A state can carry a debugger: breakpoints by chunk name and line, stepping in, over and out, the stack, locals and upvalues of a paused script, and expressions evaluated where it stopped. It is built on Luau's own debug support (`lua_breakpoint`, the `debugbreak` and `debugstep` callbacks, single-step mode), costs nothing until `State::Debug()` is called, and nothing measurable while attached and not paused.

`#include <luna/debug.hpp>` (or `<luna/luna.hpp>`).

## Attaching

```cpp
luna::Debugger debug = state.Debug();       // made on first use
debug.SetBreakpoint("boot.luau", 12);
debug.SetPauseHandler([](luna::PausedScript &script) {
  std::printf("paused at %s:%d\n", script.Chunk().c_str(), script.Line());
  for (const luna::DebugVariable &local : script.Locals())
    std::printf("  %s = %s\n", local.Name.c_str(), local.Value.c_str());
  return luna::ResumeAction::StepOver;
});
state.Execute(source, "boot.luau");
```

The debugger tracks every chunk loaded **while it exists**: `Execute`, `Spawn`, `Load`, `ExecuteFile` and modules `require` loads. Attach before loading the scripts you want to stop in. A chunk loaded earlier cannot take breakpoints, and its locals and upvalues have no names, because while a debugger is attached chunks are compiled with Luau's debug level 2, which keeps them. Without one, the defaults stand.

`Debugger` is a handle: copies share the state's debugger, and a handle does nothing once its state is gone.

## Breakpoints

| Call | Meaning |
| --- | --- |
| `SetBreakpoint(chunk, line, condition)` | Pauses at `line` of every chunk named `chunk`, loaded already or later. Returns an id. |
| `RemoveBreakpoint(id)`, `EnableBreakpoint(id, on)`, `ClearBreakpoints()` | Remove, switch off or on, remove all |
| `Breakpoints()` | Each breakpoint as a `Breakpoint` |

A chunk's name is the one given to `Execute`, `Load`, `Spawn` or the module loader: `"boot.luau"`, `"ui/menu"`, or `"luna"` for an unnamed chunk.

A `Breakpoint` reports the `Line` asked for and the `ResolvedLine` it took effect on: the first line at or after it that has code (a blank line or a comment moves down). It is 0 until a chunk of that name loads, and -1 when the chunk has no code there. `Hits` counts the pauses it caused.

A `Condition` is a Luau expression evaluated in the paused frame; the breakpoint pauses only when it is truthy. One that fails to compile or raises an error pauses too, so a mistake in it is seen.

## The pause handler

The handler runs at every pause, on the state's thread, inside the paused script. It may inspect the script and block for as long as it likes (waiting for an editor's next command, say). It must not run scripts on the state. Without a handler, a pause continues at once.

`PausedScript` is valid only inside the handler:

| Member | Meaning |
| --- | --- |
| `Reason()` | `Breakpoint`, `Step` or `Pause` |
| `BreakpointId()` | The breakpoint reached, or 0 |
| `Task()` | The paused task's handle, or 0 when the paused code is not a task (a delegate the host invoked) |
| `Chunk()`, `Line()` | Where the paused function is |
| `Frames()` | The stack: level 0 is the paused function. Each `StackFrame` has the function's name, chunk, current line and the line it starts on, and whether it is native. |
| `Locals(level)` | The locals in scope in that frame, as `DebugVariable`s |
| `Upvalues(level)` | The upvalues of the function at that level |
| `Evaluate(expression, level)` | Runs an expression where that frame is paused |

A `DebugVariable` has a name, a type as `typeof` reports it (a class's type name for an instance), and a display value: a number or boolean as written, a string quoted, anything else as its type and address. No metamethod runs to make it, so reading variables cannot run script code.

`Evaluate` sees the frame's locals and upvalues, then its globals. It converts each result with `tostring` and joins them with `", "`, and returns an `Outcome<std::string>` that carries the error when the expression fails. Text that is not an expression runs as a statement; an assignment there sets a global, not the frame's local. Breakpoints are not hit while it runs.

## Stepping

The handler's return value says what the script does next:

| `ResumeAction` | Pauses next |
| --- | --- |
| `Continue` | At the next breakpoint or pause request |
| `StepIn` | At the next line, in this function or one it calls |
| `StepOver` | At the next line of this function, or of its caller once it returns |
| `StepOut` | Once this function has returned to its caller |

Stepping follows the thread that paused, across waits: a task that steps into `task.wait(1)` pauses again on the next line when the scheduler resumes it. A coroutine it resumes inherits single-step mode but does not pause; step over the resume.

How it works: Luau checks a thread's single-step flag when its interpreter is entered, so turning the flag on from inside a hook has no effect until the next entry. When the paused thread is the running task's own coroutine, the debugger breaks out of the interpreter (`lua_break`) and the scheduler resumes the task at once, at the same instruction, now single-stepping; `Continue` does the same in the other direction. Code the host called directly (`Delegate::Invoke`, `State::Call`) and metamethods cannot be broken out of, so there stepping starts the next time that thread enters the interpreter.

## Pausing a running script

```cpp
debug.RequestPause();   // safe from any thread
```

The running script pauses at its next safepoint with `PauseReason::Pause`, as a `RequestInterrupt` would stop it. The request uses the interrupt hook, installed for the request and taken away once it is served unless something else needs it.

## Detaching

`Detach()` removes every breakpoint (restoring the patched bytecode), the handler and the hooks, and stops tracking chunks. A later `State::Debug()` starts afresh.

## Costs

- No debugger: nothing. The hooks are not installed, chunks compile as before.
- Attached, not paused: nothing on a running script. A breakpoint patches one instruction in the chunks it applies to; the rest of the code runs unchanged. The benchmark gate "Luau call loop, debugger attached, no break" holds the difference from a plain state to noise. Loading a chunk costs one more table write.
- Stepping: the stepping thread runs in Luau's single-step interpreter, with a callback per instruction, until the next pause that continues.

---

[← Previous: Statistics and profiling](statistics-and-profiling.md) · [Documentation index](README.md) · [Next: Performance →](performance.md)
