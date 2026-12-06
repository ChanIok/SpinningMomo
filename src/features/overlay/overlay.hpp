#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "utils/display/display.hpp"

namespace features::overlay {

// === 状态查询 ===

auto is_virtual_display_mode_enabled(const core::AppState& state) -> bool;
auto is_running(const core::AppState& state) -> bool;
auto is_rendering_frozen(const core::AppState& state) -> bool;
auto is_transforming(const core::AppState& state) -> bool;
auto is_virtual_display_active(const core::AppState& state) -> bool;

// === 虚拟显示器环境管理 ===

// 确保虚拟显示器可用、与展示屏不同，且分辨率/方向足以容纳目标游戏尺寸。
auto prepare_virtual_display_for_size(core::AppState& state,
                                      const utils::display::MonitorInfo& viewing_monitor,
                                      int required_width, int required_height)
    -> std::expected<utils::display::MonitorInfo, std::string>;

// 恢复本会话修改过的虚拟显示器模式快照。
auto restore_virtual_display_if_needed(core::AppState& state) -> void;

// === 叠加层生命周期 ===

// 在调用方确定的展示屏上启动叠加层。
// freeze_after_first_frame: 首帧渲染后自动冻结（供窗口变换遮罩场景使用）。
auto start_overlay(core::AppState& state, HWND target_window,
                   const utils::display::MonitorInfo& monitor_info,
                   bool freeze_after_first_frame = false) -> std::expected<void, std::string>;

// 停止叠加层。
// restore_target_window 为 true 时将目标窗口恢复回展示屏；
// restore_virtual_display 为 false 时保留虚拟屏模式，交由调用方在迁回窗口后再恢复。
auto stop_overlay(core::AppState& state, bool restore_target_window = true,
                  bool restore_virtual_display = true) -> void;

// 立即释放所有捕获与渲染资源（应用退出阶段调用）。
auto cleanup_overlay(core::AppState& state) -> void;

// 冻结/解冻画面渲染（保持当前帧）。
auto freeze_overlay(core::AppState& state) -> void;
auto unfreeze_overlay(core::AppState& state) -> void;

// === 布局与 UI 联动 ===

// 设置黑边模式；若叠加层正在运行，直接原地刷新布局与画面，无需重启叠加层。
auto set_letterbox_mode(core::AppState& state, bool enabled) -> void;

// 悬浮窗显示时通知叠加层（用于虚拟屏模式下浮窗位于内容区外时的光标接力）。
auto notify_floating_window_shown(core::AppState& state) -> void;

// === 窗口变换协同（供 features::window_control 使用） ===

// 窗口变换前准备叠加层（处理模式/展示屏切换、虚拟屏缩小提前拆离、冻结或首帧冻结启动）。
// 返回值：调用方是否需要等待叠加层首帧冻结后再执行变换。
auto begin_window_transform(core::AppState& state, HWND target_window,
                            const utils::display::MonitorInfo& viewing_monitor, int target_width,
                            int target_height) -> bool;

// 窗口变换失败时回滚叠加层变换状态。
auto abort_window_transform(core::AppState& state) -> void;

// 窗口变换完成后按实际尺寸收口（解冻继续运行或停止并还原虚拟屏）。
auto finish_window_transform(core::AppState& state, HWND target_window,
                             const utils::display::MonitorInfo& viewing_monitor) -> void;

// 窗口重置前若目标尺寸不再需要叠加层，先拆离叠加层并暂留虚拟屏待迁回后还原。
auto prepare_window_reset(core::AppState& state, const utils::display::MonitorInfo& viewing_monitor,
                          int target_width, int target_height) -> void;

}  // namespace features::overlay
