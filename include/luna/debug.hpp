#pragma once

// A debugger for the scripts a state runs: breakpoints by chunk name and line,
// stepping, stack frames, locals and upvalues, and evaluating an expression in
// a paused frame. Opt-in: a state that never calls State::Debug() pays nothing.

#include <luna/fwd.hpp>
#include <luna/state.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace luna {
namespace detail {
struct DebugCore;
} // namespace detail

enum class PauseReason : std::uint8_t {
  Breakpoint,
  Step,
  Pause,
};

enum class ResumeAction : std::uint8_t {
  // Run on until the next breakpoint or pause request.
  Continue,
  // Stop at the next line, in this function or one it calls.
  StepIn,
  // Stop at the next line of this function, or of its caller once it returns.
  StepOver,
  // Stop once this function has returned to its caller.
  StepOut,
};

struct Breakpoint {
  std::uint32_t Id = 0;
  // The chunk's name, as given to Execute, Load, Spawn or the module loader
  // ("luna" for an unnamed one).
  std::string Chunk;
  // The line asked for, and the line it took effect on: the first line at or
  // after it that has code. 0 until a chunk with that name is loaded, -1 when
  // the loaded chunk has no code there.
  int Line = 0;
  int ResolvedLine = 0;
  // Pauses only when this expression, evaluated in the paused frame, is
  // truthy. Empty for always. An expression that fails pauses too.
  std::string Condition;
  bool Enabled = true;
  std::uint64_t Hits = 0;
};

struct StackFrame {
  // 0 is the paused function, 1 its caller, and so on.
  int Level = 0;
  std::string Function;
  // The chunk it belongs to, "[C]" for a native function.
  std::string Chunk;
  // The line running now, and the line the function starts on; 0 for a native
  // function.
  int Line = 0;
  int LineDefined = 0;
  bool Native = false;
};

struct DebugVariable {
  std::string Name;
  std::string Type;
  // A display form: a number or boolean as written, a string quoted, anything
  // else as its type and address. No metamethod runs to make it.
  std::string Value;
};

// The script as it is while the pause handler runs. Valid only inside the
// handler, on the state's thread.
class PausedScript {
public:
  [[nodiscard]] PauseReason Reason() const noexcept { return Reason_; }
  [[nodiscard]] std::uint32_t BreakpointId() const noexcept { return Hit_; }
  // The scheduler's handle for the paused task, or 0 when the paused code is
  // not a task (a delegate the host invoked).
  [[nodiscard]] std::uint64_t Task() const noexcept { return Task_; }
  [[nodiscard]] const std::string &Chunk() const noexcept { return Chunk_; }
  [[nodiscard]] int Line() const noexcept { return Line_; }

  [[nodiscard]] std::vector<StackFrame> Frames() const;
  // The locals in scope in the frame at Level, innermost declaration last.
  [[nodiscard]] std::vector<DebugVariable> Locals(int Level = 0) const;
  [[nodiscard]] std::vector<DebugVariable> Upvalues(int Level = 0) const;
  // Evaluates an expression where the frame at Level is paused: its locals and
  // upvalues are in scope, then the globals. Each result is converted with
  // tostring and the results joined by ", ". Assigning to a name sets a global,
  // not the local. Breakpoints are not hit while it runs.
  [[nodiscard]] Outcome<std::string> Evaluate(std::string_view Expression,
                                              int Level = 0) const;

private:
  friend struct detail::DebugCore;
  PausedScript() = default;
  void *VM_ = nullptr;
  PauseReason Reason_ = PauseReason::Pause;
  std::uint32_t Hit_ = 0;
  std::uint64_t Task_ = 0;
  std::string Chunk_;
  int Line_ = 0;
};

// Decides what a paused script does next. It runs on the state's thread, inside
// the paused script, so it may inspect the script and block (waiting for an
// editor, say), but must not run scripts on the state.
using PauseHandler = std::function<ResumeAction(PausedScript &)>;

// A handle on a state's debugger. Copies share it; it does nothing once the
// state is gone.
class Debugger {
public:
  Debugger() = default;
  [[nodiscard]] bool IsValid() const noexcept;

  // Pauses at Line of the chunk named Chunk, in every chunk of that name
  // already loaded and every one loaded later. Returns the breakpoint's id.
  std::uint32_t SetBreakpoint(std::string_view Chunk, int Line,
                              std::string Condition = std::string());
  bool RemoveBreakpoint(std::uint32_t Id);
  bool EnableBreakpoint(std::uint32_t Id, bool Enabled);
  void ClearBreakpoints();
  [[nodiscard]] std::vector<Breakpoint> Breakpoints() const;

  // Called at every pause. Without one, a pause continues at once.
  void SetPauseHandler(PauseHandler Handler);
  // Pauses the running script at its next safepoint. Safe from any thread.
  void RequestPause();

  // Removes every breakpoint and the handler, and stops tracking chunks. A
  // later State::Debug() starts afresh.
  void Detach();

private:
  friend class State;
  Debugger(detail::Runtime *Core, std::shared_ptr<detail::Liveness> Life)
      : Runtime_(Core), Life_(std::move(Life)) {}
  [[nodiscard]] detail::DebugCore *Core() const noexcept;
  detail::Runtime *Runtime_ = nullptr;
  std::shared_ptr<detail::Liveness> Life_;
};
} // namespace luna
