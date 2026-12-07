#include "runtime.hpp"

#include <luna/async.hpp>

#include <lua.h>
#include <lualib.h>

#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace luna {
namespace detail {
struct PromiseCore {
  enum class Phase : std::uint8_t { Pending, Resolved, Rejected };
  std::mutex Lock;
  Phase State = Phase::Pending;
  std::function<int(lua_State *)> Push;
  std::string Error;
  std::shared_ptr<Mailbox> Mail;
};

std::shared_ptr<PromiseCore> MakePromiseCore() {
  return std::make_shared<PromiseCore>();
}

bool IsPromiseSettled(const PromiseCore &Core) {
  std::lock_guard<std::mutex> Guard(const_cast<PromiseCore &>(Core).Lock);
  return Core.State != PromiseCore::Phase::Pending;
}

void RunDetached(std::function<void()> Work) {
  std::thread(std::move(Work)).detach();
}

namespace {
// What a waiting task is resumed with: the value, or the rejection raised as
// an error at the call that waited ("chunk:line: message").
std::function<int(void *)> ResumeWith(std::shared_ptr<PromiseCore> Core) {
  return [Core = std::move(Core)](void *VM) -> int {
    auto *L = static_cast<lua_State *>(VM);
    lua_checkstack(L, 16);
    if (Core->State == PromiseCore::Phase::Resolved) {
      const int Base = lua_gettop(L);
      try {
        return Core->Push(L);
      } catch (const std::exception &Thrown) {
        lua_settop(L, Base);
        lua_pushstring(L, Thrown.what());
        return -1;
      }
    }
    luaL_where(L, 1);
    lua_pushlstring(L, Core->Error.data(), Core->Error.size());
    lua_concat(L, 2);
    return -1;
  };
}
} // namespace

void SettlePromise(const std::shared_ptr<PromiseCore> &Core, bool Resolved,
                   std::function<int(lua_State *)> Push, std::string Error) {
  std::shared_ptr<Mailbox> Mail;
  {
    std::lock_guard<std::mutex> Guard(Core->Lock);
    if (Core->State != PromiseCore::Phase::Pending)
      return;
    Core->State =
        Resolved ? PromiseCore::Phase::Resolved : PromiseCore::Phase::Rejected;
    Core->Push = std::move(Push);
    Core->Error = std::move(Error);
    Mail = Core->Mail;
  }
  // Nobody waits yet: the first await finds it settled and needs no wake.
  if (Mail)
    PostToMailbox(*Mail, Core.get(), ResumeWith(Core));
}

int AwaitPromise(lua_State *L, const std::shared_ptr<PromiseCore> &Core) {
  Runtime *R = RuntimeFromLua(L);
  std::unique_lock<std::mutex> Guard(Core->Lock);
  switch (Core->State) {
  case PromiseCore::Phase::Resolved: {
    const std::function<int(lua_State *)> Push = Core->Push;
    Guard.unlock();
    return Push(L);
  }
  case PromiseCore::Phase::Rejected:
    throw std::runtime_error(Core->Error);
  case PromiseCore::Phase::Pending:
    break;
  }
  if (!R)
    throw std::runtime_error("the promise has no state to wait in");
  if (Core->Mail && Core->Mail != R->Mail)
    throw std::runtime_error("the promise is awaited in another state");
  // Set under the lock, so a Resolve on another thread either happened before
  // (and was seen above) or will post to this mailbox.
  Core->Mail = R->Mail;
  Guard.unlock();
  SuspendCurrentChunkUntil(L, Core.get());
  return 0;
}
} // namespace detail
} // namespace luna
