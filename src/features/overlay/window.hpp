#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/state.hpp"

namespace features::overlay::window {

// 创建叠加层窗口
auto create_overlay_window(HINSTANCE instance, core::AppState& state)
    -> std::expected<HWND, std::string>;

// 初始化叠加层窗口系统
auto initialize_overlay_window(core::AppState& state, HINSTANCE instance)
    -> std::expected<void, std::string>;

// 显示叠加层窗口（首次显示）
auto show_overlay_window_first_time(core::AppState& state) -> std::expected<void, std::string>;

// 隐藏叠加层窗口
auto hide_overlay_window(core::AppState& state) -> void;

// 更新叠加层窗口尺寸
auto set_overlay_window_size(core::AppState& state, int game_width, int game_height) -> void;

// 按当前叠加层模式同步叠加层窗口样式（单屏移窗穿透 / 虚拟屏接管点击）
auto configure_overlay_window_mode(core::AppState& state) -> void;

// 销毁叠加层窗口
auto destroy_overlay_window(core::AppState& state) -> void;

// 注销叠加层窗口类
auto unregister_overlay_window_class(HINSTANCE instance) -> void;

// 撤销叠加层在 MoveWindow 模式下施加到目标窗口的分层透明样式
auto restore_target_window_style(core::AppState& state) -> void;

// 恢复游戏窗口位置与激活状态
auto restore_game_window(core::AppState& state) -> void;

}  // namespace features::overlay::window
