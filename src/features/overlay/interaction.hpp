#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::interaction {

// 初始化交互系统（钩子等）
auto initialize_interaction(core::AppState& state) -> std::expected<void, std::string>;

// 处理叠加层窗口消息
auto handle_overlay_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                            LPARAM lParam) -> std::pair<bool, LRESULT>;

// 安装窗口事件钩子
auto install_window_event_hook(core::AppState& state) -> std::expected<void, std::string>;

// 卸载所有钩子
auto uninstall_hooks(core::AppState& state) -> void;

// 更新游戏窗口位置
auto update_game_window_position(core::AppState& state) -> void;

// 虚拟显示器模式：轮询更新光标路由状态（跨边进出物理桌面 + 浮窗无感接力）
auto update_virtual_display_cursor(core::AppState& state) -> void;

// 虚拟显示器模式：处理 timer_window 收到的被动只读 WM_INPUT，用于贴边向外推时跨出虚拟屏
auto handle_raw_mouse_input(core::AppState& state, HRAWINPUT raw_input) -> void;

// 虚拟显示器模式：响应悬浮窗显示通知
auto handle_floating_window_shown(core::AppState& state) -> void;

// 虚拟显示器模式：若当前光标留在虚拟屏上，则按相对位置瞬移回物理展示屏
auto return_cursor_to_viewing_monitor(core::AppState& state) -> void;

// 处理窗口事件
auto handle_window_event(core::AppState& state, DWORD event, HWND hwnd) -> void;

// 同步当前前台窗口对应的焦点状态
auto refresh_focus_state(core::AppState& state) -> void;

// 清理交互资源
auto cleanup_interaction(core::AppState& state) -> void;

// 禁止任务栏重绘
auto suppress_taskbar_redraw(core::AppState& state) -> void;

// 恢复任务栏重绘
auto restore_taskbar_redraw(core::AppState& state) -> void;

}  // namespace features::overlay::interaction
