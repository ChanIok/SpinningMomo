#pragma once

#include "vendor/std.hpp"

namespace core::dialog_service {

struct DialogServiceState {
  std::jthread worker_thread;

  // 回调参数 cancelled 为 true 表示关闭阶段尚未开始显示即被取消。
  std::queue<std::move_only_function<void(bool cancelled)>> task_queue;
  std::mutex queue_mutex;
  std::condition_variable condition;

  std::atomic<bool> is_running{false};
  std::atomic<bool> shutdown_requested{false};
};

}  // namespace core::dialog_service
