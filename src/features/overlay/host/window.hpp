#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::host::window {

// 确保 overlay_hwnd 已创建（跨会话复用）
auto ensure_overlay_window(core::AppState& state) -> std::expected<void, std::string>;

// 根据当前模式同步 overlay_hwnd 窗口样式（MoveWindow 穿透 / VirtualDisplay 接收点击）
auto configure_overlay_window_mode(core::AppState& state) -> void;

// 按游戏分辨率与黑边配置更新 overlay_hwnd 尺寸和位置
auto apply_window_layout(core::AppState& state, int game_width, int game_height) -> void;

// 首帧渲染完成后显示 overlay_hwnd，并触发当前模式的首帧初始化钩子
auto show_overlay_window_first_time(core::AppState& state) -> std::expected<void, std::string>;

// 隐藏 overlay_hwnd
auto hide_overlay_window(core::AppState& state) -> void;

// 向 overlay_hwnd 同步投递控制消息（窗口无效时返回 false）
auto send_control_message(HWND overlay_hwnd, UINT message) -> bool;

// 销毁 overlay_hwnd 并注销窗口类（应用退出阶段使用）
auto destroy_overlay_window(core::AppState& state) -> void;

}  // namespace features::overlay::host::window
