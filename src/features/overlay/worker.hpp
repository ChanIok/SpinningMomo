#pragma once

#include "vendor/std.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::worker {

// 启动单一后台交互工作线程（WinEventHook + 定时轮询 + VirtualDisplay 被动 WM_INPUT）
auto start_worker(core::AppState& state) -> std::expected<void, std::string>;

// 请求停止交互工作线程并投递 WM_QUIT
auto stop_worker(core::AppState& state) -> void;

// 等待交互工作线程完全退出
auto wait_for_worker(core::AppState& state) -> void;

// 请求工作线程按当前系统前台窗口同步一次焦点状态（线程安全）
auto request_focus_sync(core::AppState& state) -> void;

// 通知工作线程悬浮窗已显示（用于 VirtualDisplay 浮窗光标接力，线程安全）
auto post_floating_window_shown(core::AppState& state) -> void;

}  // namespace features::overlay::worker
