#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::modes::move_window {

// 首帧显示后给目标窗口施加 WS_EX_LAYERED + alpha=1，使其透明但仍可接收穿透点击
auto on_first_frame_shown(core::AppState& state) -> std::expected<void, std::string>;

// 将目标游戏窗口 Z 序紧贴在 overlay_hwnd 后方（仅在 overlay_hwnd 主线程调用）
auto place_target_behind_overlay(HWND target_window, HWND overlay_hwnd) -> void;

// 60Hz 定时回调：按鼠标在叠加层内容区内的相对位置反向平移目标游戏窗口
auto on_timer_tick(core::AppState& state) -> void;

// 前台窗口变化回调（在 worker 线程调用）：维护焦点、通知 Z 序同步与任务栏防闪烁
auto on_foreground_changed(core::AppState& state, HWND fg_hwnd) -> void;

// 窗口变换结束且仍需叠加层时恢复任务栏重绘压制
auto on_transform_finished(core::AppState& state) -> void;

// 无条件撤销 MoveWindow 模式施加给目标窗口的分层透明样式
auto restore_target_window_style(core::AppState& state) -> void;

// 停止叠加层时将游戏窗口居中恢复到展示屏并激活
auto restore_game_window(core::AppState& state) -> void;

// 清理 MoveWindow 模式遗留的系统状态（恢复任务栏重绘）
auto cleanup(core::AppState& state) -> void;

}  // namespace features::overlay::modes::move_window
