#include <luna/pool.hpp>

#include "runtime.hpp"

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace luna {
namespace detail {
struct PoolCore {
  StatePoolOptions Options;
  mutable std::mutex Lock;
  std::vector<std::unique_ptr<State>> Idle;
  // States returned while their own script ran: they cannot be reset or
  // destroyed then, so they wait for a later Acquire on the thread running
  // that script.
  std::vector<std::pair<std::unique_ptr<State>, std::thread::id>> Busy;
  std::size_t Leased = 0;
  std::size_t Created = 0;

  std::unique_ptr<State> Make() {
    StateOptions Settings = Options.Options;
    Settings.IsolateGlobals = true;
    Settings.Sandbox = true;
    auto Made = std::make_unique<State>(Settings);
    if (!Made->IsReady())
      throw std::runtime_error("the state could not be made");
    if (Options.Setup)
      Options.Setup(*Made);
    Made->LockConfiguration();
    {
      std::lock_guard<std::mutex> Guard(Lock);
      ++Created;
    }
    return Made;
  }

  // A running state must wait; a state that failed to reset is discarded.
  bool IsBusy(State &Held) const noexcept {
    const Runtime *R = Held.GetRuntime();
    return R && (R->HasRunning || R->PumpDepth != 0 || R->SpareBusy);
  }

  void Return(std::unique_ptr<State> Held) {
    if (!Held)
      return;
    if (Options.OnRelease) {
      try {
        Options.OnRelease(*Held);
      } catch (...) {
      }
    }
    const bool Clean = Held->Reset();
    std::lock_guard<std::mutex> Guard(Lock);
    --Leased;
    if (!Clean && IsBusy(*Held))
      Busy.emplace_back(std::move(Held), std::this_thread::get_id());
    else if (Clean && Idle.size() < Options.MaxIdle)
      Idle.push_back(std::move(Held));
  }

  // Resets the states this thread set aside, now that their scripts may have
  // returned.
  void Settle() {
    const std::thread::id Here = std::this_thread::get_id();
    std::vector<std::unique_ptr<State>> Mine;
    {
      std::lock_guard<std::mutex> Guard(Lock);
      for (auto Entry = Busy.begin(); Entry != Busy.end();) {
        if (Entry->second == Here) {
          Mine.push_back(std::move(Entry->first));
          Entry = Busy.erase(Entry);
        } else {
          ++Entry;
        }
      }
    }
    for (std::unique_ptr<State> &Held : Mine) {
      const bool Clean = Held->Reset();
      std::lock_guard<std::mutex> Guard(Lock);
      if (!Clean && IsBusy(*Held))
        Busy.emplace_back(std::move(Held), Here);
      else if (Clean && Idle.size() < Options.MaxIdle)
        Idle.push_back(std::move(Held));
    }
  }
};
} // namespace detail

StatePool::Lease &StatePool::Lease::operator=(Lease &&Other) noexcept {
  if (this != &Other) {
    Release();
    Pool = std::move(Other.Pool);
    Held = std::move(Other.Held);
  }
  return *this;
}

StatePool::Lease::~Lease() { Release(); }

void StatePool::Lease::Release() {
  if (Pool && Held)
    Pool->Return(std::move(Held));
  Held.reset();
  Pool.reset();
}

StatePool::StatePool(StatePoolOptions Options)
    : Core(std::make_shared<detail::PoolCore>()) {
  Core->Options = std::move(Options);
}

StatePool::~StatePool() = default;

StatePool::Lease StatePool::Acquire() {
  Core->Settle();
  Lease Taken;
  Taken.Pool = Core;
  {
    std::lock_guard<std::mutex> Guard(Core->Lock);
    if (!Core->Idle.empty()) {
      Taken.Held = std::move(Core->Idle.back());
      Core->Idle.pop_back();
    }
    ++Core->Leased;
  }
  if (!Taken.Held) {
    try {
      Taken.Held = Core->Make();
    } catch (...) {
      std::lock_guard<std::mutex> Guard(Core->Lock);
      --Core->Leased;
      Taken.Pool.reset();
      throw;
    }
  }
  return Taken;
}

void StatePool::Prewarm(std::size_t Count) {
  Count = std::min(Count, Core->Options.MaxIdle);
  for (;;) {
    {
      std::lock_guard<std::mutex> Guard(Core->Lock);
      if (Core->Idle.size() >= Count)
        return;
    }
    std::unique_ptr<State> Made = Core->Make();
    std::lock_guard<std::mutex> Guard(Core->Lock);
    if (Core->Idle.size() < Count)
      Core->Idle.push_back(std::move(Made));
  }
}

std::size_t StatePool::Idle() const {
  std::lock_guard<std::mutex> Guard(Core->Lock);
  return Core->Idle.size();
}

std::size_t StatePool::Leased() const {
  std::lock_guard<std::mutex> Guard(Core->Lock);
  return Core->Leased;
}

std::size_t StatePool::Created() const {
  std::lock_guard<std::mutex> Guard(Core->Lock);
  return Core->Created;
}
} // namespace luna
