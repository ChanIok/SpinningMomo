#pragma once

#include "vendor/std.hpp"

#include "vendor/asio.hpp"

namespace core::async {

// 将外部线程（WorkerPool、Dialog STA、Gallery 协调器等）的回调结果安全切回当前协程执行器。
// 按值接收 submit，避免惰性协程初始挂起期间转发引用悬空。
template <typename Result, typename SubmitFn>
auto await_callback(SubmitFn submit) -> asio::awaitable<Result> {
  auto executor = co_await asio::this_coro::executor;
  asio::use_awaitable_t<> token;

  co_return co_await asio::async_initiate<asio::use_awaitable_t<>, void(Result)>(
      [executor = std::move(executor), submit = std::move(submit)](auto handler) mutable {
        using Handler = std::decay_t<decltype(handler)>;
        struct SharedCompletion {
          asio::any_io_executor executor;
          std::atomic<bool> completed{false};
          std::optional<Handler> handler;

          SharedCompletion(asio::any_io_executor exec, Handler&& h)
              : executor(std::move(exec)), handler(std::move(h)) {}
        };

        auto state = std::make_shared<SharedCompletion>(std::move(executor), std::move(handler));

        // 按值保留 state 副本，即使同一个 complete 对象被重复或并发调用也不会空指针解引用。
        auto complete = [state](Result result) {
          if (state->completed.exchange(true, std::memory_order_acq_rel)) {
            return;
          }
          auto exec = state->executor;
          asio::post(exec, [state, result = std::move(result)]() mutable {
            auto h = std::move(*state->handler);
            state->handler.reset();
            h(std::move(result));
          });
        };

        std::invoke(std::move(submit), std::move(complete));
      },
      token);
}

}  // namespace core::async
