#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::modes::virtual_display::cursor_router {

// 120Hz 定时回调（worker 线程）：驱动三态光标状态机并按需触发独立光标重绘
auto on_timer_tick(core::AppState& state) -> void;

// 前台窗口变化回调（worker 线程）：游戏获焦时路由光标入虚拟屏，失焦时归还物理屏
auto on_foreground_changed(core::AppState& state, HWND fg_hwnd) -> void;

// 被动只读 WM_INPUT 回调（worker 线程）：累计贴边向外推力以支持跨边离开虚拟屏
auto on_raw_mouse_input(core::AppState& state, HRAWINPUT raw_input) -> void;

// 悬浮窗呼出回调（worker 线程）：浮窗位于画面内容区外时将真光标直接交接到浮窗中心
auto on_floating_window_shown(core::AppState& state) -> void;

// overlay_hwnd 鼠标点击回调（主线程）：游戏失焦时点击画面内容区重新激活游戏窗口
auto on_overlay_click(core::AppState& state) -> void;

// 若当前光标滞留在虚拟屏上，按相对位置瞬移回物理展示屏并还原鼠标速度与裁剪区
auto return_cursor_to_viewing_monitor(core::AppState& state) -> void;

// 清理系统级光标副作用（还原鼠标速度与 ClipCursor）
auto cleanup(core::AppState& state) -> void;

}  // namespace features::overlay::modes::virtual_display::cursor_router
