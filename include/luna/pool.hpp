#pragma once

// A pool of ready states: each is set up once, leased to run scripts, and
// reset when it comes back, so the next lease starts clean without paying for
// a new VM and its registrations.

#include <luna/fwd.hpp>
#include <luna/state.hpp>

#include <cstddef>
#include <functional>
#include <memory>

namespace luna {
namespace detail {
struct PoolCore;
} // namespace detail

struct StatePoolOptions {
  // The options every state is made with. IsolateGlobals and Sandbox are
  // turned on: scripts keep their globals to themselves, and cannot change the
  // standard library or the bindings.
  StateOptions Options;
  // Registers the bindings and sets the module loader. It runs once per state,
  // after which the state's configuration is locked.
  std::function<void(State &)> Setup;
  // Runs as a lease comes back, before the reset: clear what the host keeps
  // for a lease, such as script handlers connected to host signals.
  std::function<void(State &)> OnRelease;
  // States kept for later leases; one more is destroyed when it comes back.
  std::size_t MaxIdle = 4;
};

// Safe to use from several threads: each lease is one state, used by one
// thread at a time, and Acquire and a lease's return are guarded. Setup and
// OnRelease run on the thread that acquires or returns, outside the guard, so
// with leases on several threads they can run at the same time.
class StatePool {
public:
  // A state on loan. Destroying the lease, or Release(), gives it back.
  class Lease {
  public:
    Lease() = default;
    Lease(Lease &&Other) noexcept = default;
    Lease &operator=(Lease &&Other) noexcept;
    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;
    ~Lease();

    [[nodiscard]] State *Get() const noexcept { return Held.get(); }
    [[nodiscard]] State &operator*() const noexcept { return *Held; }
    [[nodiscard]] State *operator->() const noexcept { return Held.get(); }
    [[nodiscard]] explicit operator bool() const noexcept {
      return Held != nullptr;
    }
    void Release();

  private:
    friend class StatePool;
    std::shared_ptr<detail::PoolCore> Pool;
    std::unique_ptr<State> Held;
  };

  explicit StatePool(StatePoolOptions Options);
  ~StatePool();
  StatePool(const StatePool &) = delete;
  StatePool &operator=(const StatePool &) = delete;

  // An idle state if there is one, else a new one, set up. An exception Setup
  // throws reaches the caller.
  [[nodiscard]] Lease Acquire();
  // Makes states until Count are idle (up to MaxIdle), so the first leases
  // need not.
  void Prewarm(std::size_t Count);

  [[nodiscard]] std::size_t Idle() const;
  [[nodiscard]] std::size_t Leased() const;
  // States ever made.
  [[nodiscard]] std::size_t Created() const;

private:
  std::shared_ptr<detail::PoolCore> Core;
};
} // namespace luna
