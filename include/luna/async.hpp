#pragma once

// Native async: a bound function returns a Promise, and the script that called
// it waits for the promise to settle without parking a thread. The host settles
// it from any thread.

#include <luna/state.hpp>

#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace luna {
namespace detail {
struct Mailbox;

struct PromiseCore;
std::shared_ptr<PromiseCore> MakePromiseCore();
bool IsPromiseSettled(const PromiseCore &Core);

void RunDetached(std::function<void()> Work);

void SettlePromise(const std::shared_ptr<PromiseCore> &Core, bool Resolved,
                   std::function<int(lua_State *)> Push, std::string Error);

// What a bound function returning a promise does with it: a settled promise
// gives its values (or raises its error) at once; a pending one parks the
// calling task until it settles. Returns the values pushed.
int AwaitPromise(lua_State *L, const std::shared_ptr<PromiseCore> &Core);

// Shared by every copy of one Promise; the last one to go rejects a promise
// nobody settled, so a waiting script is not left parked forever.
struct PromiseOwner {
  std::shared_ptr<PromiseCore> Core = MakePromiseCore();
  PromiseOwner() = default;
  PromiseOwner(const PromiseOwner &) = delete;
  PromiseOwner &operator=(const PromiseOwner &) = delete;
  ~PromiseOwner() {
    if (Core)
      SettlePromise(Core, false, nullptr, "the promise was abandoned");
  }
};
} // namespace detail

// A value that will be ready later. Returned from a bound function, it makes
// the calling script wait for it as a native `wait` does: the task yields, no
// thread is parked, and it resumes with the value at the state's next Tick (or
// Execute or Await pump) after Resolve. Reject makes the call raise the
// message instead. Resolve and Reject are safe from any thread; the first one
// wins. Copies share one promise.
//
//   registry.Register("fetch", [&pool](std::string url) {
//     luna::Promise<std::string> Result;
//     pool.Run([Result, url] { Result.Resolve(Download(url)); });
//     return Result;
//   });
//
// A promise is awaited in one state. When every copy is gone unsettled, it
// rejects with "the promise was abandoned".
template <class T = void> class Promise {
public:
  Promise() : Owner(std::make_shared<detail::PromiseOwner>()) {}

  // T is copied for each script that waits on the promise.
  void Resolve(T Value) const {
    detail::SettlePromise(
        Owner->Core, true,
        [Kept = std::move(Value)](lua_State *L) {
          T Copy = Kept;
          return detail::WriteReturn(L, std::move(Copy));
        },
        std::string());
  }

  void Reject(std::string Message) const {
    detail::SettlePromise(Owner->Core, false, nullptr, std::move(Message));
  }

  [[nodiscard]] bool IsSettled() const {
    return detail::IsPromiseSettled(*Owner->Core);
  }

  [[nodiscard]] const std::shared_ptr<detail::PromiseCore> &Core() const {
    return Owner->Core;
  }

private:
  std::shared_ptr<detail::PromiseOwner> Owner;
};

template <> class Promise<void> {
public:
  Promise() : Owner(std::make_shared<detail::PromiseOwner>()) {}

  void Resolve() const {
    detail::SettlePromise(
        Owner->Core, true, [](lua_State *) { return 0; }, std::string());
  }

  void Reject(std::string Message) const {
    detail::SettlePromise(Owner->Core, false, nullptr, std::move(Message));
  }

  [[nodiscard]] bool IsSettled() const {
    return detail::IsPromiseSettled(*Owner->Core);
  }

  [[nodiscard]] const std::shared_ptr<detail::PromiseCore> &Core() const {
    return Owner->Core;
  }

private:
  std::shared_ptr<detail::PromiseOwner> Owner;
};

// Runs Work through Post (a host executor taking std::function<void()>) and
// returns a promise of its result. An exception Work throws rejects the promise
// with its message. Without Post, the work runs on a thread of its own.
//
//   registry.Register("hash", [](std::string data) {
//     return luna::Async([data] { return Sha256(data); });
//   });
template <class F, class Submit> auto Async(F &&Work, Submit &&Post) {
  using R = std::invoke_result_t<std::decay_t<F>>;
  Promise<R> Result;
  auto Job = std::make_shared<std::decay_t<F>>(std::forward<F>(Work));
  std::forward<Submit>(Post)(std::function<void()>([Result, Job] {
    try {
      if constexpr (std::is_void_v<R>) {
        (*Job)();
        Result.Resolve();
      } else {
        Result.Resolve((*Job)());
      }
    } catch (const std::exception &Thrown) {
      Result.Reject(Thrown.what());
    } catch (...) {
      Result.Reject("the work threw");
    }
  }));
  return Result;
}

// Without a host executor, run the work on a thread of its own.
template <class F> auto Async(F &&Work) {
  return Async(std::forward<F>(Work), &detail::RunDetached);
}

// A promise of what a std::future (or anything with a blocking get()) delivers,
// waited for on a thread of its own.
template <class Future> auto FromFuture(Future Waiting) {
  using T = std::decay_t<decltype(Waiting.get())>;
  Promise<T> Result;
  auto Shared = std::make_shared<Future>(std::move(Waiting));
  detail::RunDetached([Result, Shared] {
    Future &Waiting = *Shared;
    try {
      if constexpr (std::is_void_v<T>) {
        Waiting.get();
        Result.Resolve();
      } else {
        Result.Resolve(Waiting.get());
      }
    } catch (const std::exception &Thrown) {
      Result.Reject(Thrown.what());
    } catch (...) {
      Result.Reject("the future failed");
    }
  });
  return Result;
}

namespace detail {
template <class T> struct CustomCodec<Promise<T>, void> {
  static constexpr bool Enabled = true;
  static bool Read(lua_State *, int, Promise<T> &, ArgError &Error) {
    Error.Set("a promise cannot be read from a script");
    return false;
  }
  static bool Accepts(lua_State *, int) { return false; }
  static int Write(lua_State *L, const Promise<T> &Pending) {
    return AwaitPromise(L, Pending.Core());
  }
  static void Describe(std::string &Out) {
    if constexpr (std::is_void_v<T>)
      Out += "()";
    else
      AppendReturns<T>(Out);
  }
  static void DescribeReturn(std::string &Out) { Describe(Out); }
};
} // namespace detail
} // namespace luna
