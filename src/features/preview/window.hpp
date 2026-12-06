#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::preview::window {

// 初始化预览窗口系统
auto initialize_preview_window(core::AppState& state, HINSTANCE instance)
    -> std::expected<void, std::string>;

// 计算并应用预览窗口尺寸
auto set_preview_window_size(core::AppState& state, int capture_width, int capture_height) -> void;

// 显示窗口
auto show_preview_window(core::AppState& state) -> void;

// 隐藏窗口
auto hide_preview_window(core::AppState& state) -> void;

}  // namespace features::preview::window
