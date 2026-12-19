#pragma once

#include "vendor/std.hpp"

#include "vendor/asio.hpp"

#include "core/async/completion.hpp"
#include "core/state/app_state.hpp"

namespace core::worker_pool {

// 启动工作线程池
auto start(core::AppState& state, size_t thread_count = 0) -> std::expected<void, std::string>;

// 停止工作线程池（优雅关闭）
auto stop(core::AppState& state) -> void;

// 检查线程池是否正在运行
auto is_running(const core::AppState& state) -> bool;

// 提交任务到线程池
auto submit_task(core::AppState& state, std::move_only_function<void()> task) -> bool;

// 在 WorkerPool 中执行返回 std::expected<T, std::string> 的同步重任务，完成后切回当前协程。
// 按值接收 fn，避免惰性协程初始挂起期间转发引用悬空。
template <typename Fn, typename Result = std::decay_t<std::invoke_result_t<Fn&>>>
  requires std::invocable<Fn&> && requires { typename Result::value_type; } &&
           std::same_as<Result, std::expected<typename Result::value_type, std::string>>
auto run(core::AppState& state, Fn fn) -> asio::awaitable<Result> {
  if (!is_running(state)) {
    co_return std::unexpected("WorkerPool is unavailable");
  }

  co_return co_await core::async::await_callback<Result>(
      [&state, fn = std::move(fn)](auto complete) mutable {
        const auto submitted = submit_task(state, [fn = std::move(fn), complete]() mutable {
          // 直接构造返回值，兼容仅可移动构造、不可赋值的返回类型。
          auto invoke_task = [&]() -> Result {
            try {
              return std::invoke(fn);
            } catch (const std::exception& e) {
              return std::unexpected(std::string("WorkerPool task failed: ") + e.what());
            } catch (...) {
              return std::unexpected("WorkerPool task failed: unknown error");
            }
          };
          complete(invoke_task());
        });

        if (!submitted) {
          complete(std::unexpected("WorkerPool is unavailable"));
        }
      });
}

// 获取工作线程数量
auto get_thread_count(const core::AppState& state) -> size_t;

// 获取待处理任务数量
auto get_pending_tasks(core::AppState& state) -> size_t;

}  // namespace core::worker_pool
