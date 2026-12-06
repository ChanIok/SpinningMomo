#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::host::capture {

// 初始化 WGC 捕获会话
auto initialize_capture(core::AppState& state, HWND target_window, int width, int height)
    -> std::expected<void, std::string>;

// 启动帧捕获
auto start_capture(core::AppState& state) -> std::expected<void, std::string>;

// 停止帧捕获（保留帧池供短时间重启或 3 秒延迟清理）
auto stop_capture(core::AppState& state) -> void;

// 彻底释放 WGC 捕获资源
auto cleanup_capture(core::AppState& state) -> void;

}  // namespace features::overlay::host::capture
