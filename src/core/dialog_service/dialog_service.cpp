#include "core/dialog_service/dialog_service.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/wil.hpp"
#include "vendor/windows.hpp"

#include "core/async/completion.hpp"
#include "core/dialog_service/state.hpp"
#include "core/state/app_state.hpp"
#include "utils/dialog/dialog.hpp"
#include "utils/logger/logger.hpp"

namespace core::dialog_service {

namespace detail {

auto run_worker_loop(core::dialog_service::DialogServiceState& service, std::stop_token stop_token)
    -> void {
  auto com_init = wil::CoInitializeEx(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  while (true) {
    std::move_only_function<void(bool)> task;

    {
      std::unique_lock lock(service.queue_mutex);
      service.condition.wait(lock, [&service, &stop_token] {
        return stop_token.stop_requested() || service.shutdown_requested.load() ||
               !service.task_queue.empty();
      });

      if (stop_token.stop_requested() || service.shutdown_requested.load()) {
        break;
      }

      if (!service.task_queue.empty()) {
        task = std::move(service.task_queue.front());
        service.task_queue.pop();
      }
    }

    if (!task) {
      continue;
    }

    try {
      task(false);
    } catch (const std::exception& e) {
      Logger().error("DialogService task execution error: {}", e.what());
    } catch (...) {
      Logger().error("DialogService task execution unknown error");
    }
  }
}

template <typename Result>
using DialogResult = std::expected<Result, std::string>;

// 按值接收 task，避免惰性协程初始挂起期间转发引用悬空。
template <typename Result, typename Task>
  requires std::invocable<Task&> && std::same_as<std::invoke_result_t<Task&>, DialogResult<Result>>
auto submit_dialog_task(core::dialog_service::DialogServiceState& service, Task task)
    -> asio::awaitable<DialogResult<Result>> {
  if (!service.is_running.load()) {
    co_return std::unexpected("DialogService is not running");
  }

  if (service.shutdown_requested.load()) {
    co_return std::unexpected("DialogService is shutting down");
  }

  co_return co_await core::async::await_callback<DialogResult<Result>>(
      [&service, task = std::move(task)](auto complete) mutable {
        try {
          {
            std::lock_guard lock(service.queue_mutex);
            if (!service.is_running.load()) {
              complete(std::unexpected("DialogService is not running"));
              return;
            }
            if (service.shutdown_requested.load()) {
              complete(std::unexpected("DialogService is shutting down"));
              return;
            }

            service.task_queue.push([task = std::move(task), complete](bool cancelled) mutable {
              if (cancelled) {
                complete(std::unexpected("DialogService is shutting down"));
                return;
              }
              auto invoke_dialog = [&]() -> DialogResult<Result> {
                try {
                  return std::invoke(task);
                } catch (const std::exception& e) {
                  return std::unexpected(std::string("Dialog task failed: ") + e.what());
                } catch (...) {
                  return std::unexpected("Dialog task failed: unknown error");
                }
              };
              complete(invoke_dialog());
            });
          }

          service.condition.notify_one();
        } catch (const std::exception& e) {
          complete(std::unexpected(std::string("Failed to submit dialog task: ") + e.what()));
        } catch (...) {
          complete(std::unexpected("Failed to submit dialog task: unknown error"));
        }
      });
}

}  // namespace detail

auto start(core::AppState& state) -> std::expected<void, std::string> {
  if (!state.dialog_service) {
    return std::unexpected("DialogServiceState is not initialized");
  }
  auto& service = *state.dialog_service;

  if (service.is_running.exchange(true)) {
    Logger().warn("DialogService already started");
    return std::unexpected("DialogService already started");
  }

  try {
    service.shutdown_requested = false;
    service.worker_thread = std::jthread(
        [&service](std::stop_token stop_token) { detail::run_worker_loop(service, stop_token); });

    Logger().info("DialogService started successfully");
    return {};
  } catch (const std::exception& e) {
    service.is_running = false;
    service.shutdown_requested = false;
    return std::unexpected(std::string("Failed to start DialogService: ") + e.what());
  }
}

auto stop(core::AppState& state) -> void {
  if (!state.dialog_service) {
    return;
  }
  auto& service = *state.dialog_service;
  if (!service.is_running.exchange(false)) {
    return;
  }

  Logger().info("Stopping DialogService");

  // 锁内关闭提交入口并取出尚未开始的任务，防止 condition_variable 丢唤醒与遗弃排队协程。
  std::queue<std::move_only_function<void(bool)>> cancelled_tasks;
  {
    std::lock_guard lock(service.queue_mutex);
    service.shutdown_requested = true;
    service.task_queue.swap(cancelled_tasks);
  }
  service.condition.notify_all();

  while (!cancelled_tasks.empty()) {
    auto task = std::move(cancelled_tasks.front());
    cancelled_tasks.pop();
    if (!task) {
      continue;
    }
    try {
      task(true);
    } catch (const std::exception& e) {
      Logger().error("DialogService task cancel handler error: {}", e.what());
    } catch (...) {
      Logger().error("DialogService task cancel handler unknown error");
    }
  }

  if (service.worker_thread.joinable()) {
    service.worker_thread.request_stop();
    service.worker_thread.join();
  }

  service.shutdown_requested = false;
  Logger().info("DialogService stopped");
}

auto open_file(core::AppState& state, utils::dialog::FileSelectorParams params, HWND hwnd)
    -> asio::awaitable<std::expected<utils::dialog::FileSelectorResult, std::string>> {
  if (!state.dialog_service) {
    co_return std::unexpected("DialogService state is not initialized");
  }

  co_return co_await detail::submit_dialog_task<utils::dialog::FileSelectorResult>(
      *state.dialog_service,
      [params = std::move(params), hwnd]() { return utils::dialog::select_file(params, hwnd); });
}

auto open_folder(core::AppState& state, utils::dialog::FolderSelectorParams params, HWND hwnd)
    -> asio::awaitable<std::expected<utils::dialog::FolderSelectorResult, std::string>> {
  if (!state.dialog_service) {
    co_return std::unexpected("DialogService state is not initialized");
  }

  co_return co_await detail::submit_dialog_task<utils::dialog::FolderSelectorResult>(
      *state.dialog_service,
      [params = std::move(params), hwnd]() { return utils::dialog::select_folder(params, hwnd); });
}

}  // namespace core::dialog_service
