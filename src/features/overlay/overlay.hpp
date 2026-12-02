#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "utils/display/display.hpp"

namespace features::overlay {

// 检查配置是否启用虚拟显示器承载模式
auto is_virtual_display_mode_enabled(const core::AppState& state) -> bool;

// 确保虚拟显示器可用、与展示屏不同，且分辨率/方向足以容纳目标游戏尺寸。
// 首次切换前的模式快照保存在 OverlayState 中，供停止叠加层时恢复。
auto prepare_virtual_display_for_size(core::AppState& state,
                                      const utils::display::MonitorInfo& viewing_monitor,
                                      int required_width, int required_height)
    -> std::expected<utils::display::MonitorInfo, std::string>;

// 恢复本会话修改过的虚拟显示器模式快照
auto restore_virtual_display_if_needed(core::AppState& state) -> void;

// 悬浮窗显示时通知叠加层（用于虚拟屏模式下浮窗位于内容区外时的光标接力）
auto notify_floating_window_shown(core::AppState& state) -> void;

// 在调用方确定的屏幕上开始叠加层捕捉。
// freeze_after_first_frame: 首帧渲染后自动冻结（用于窗口变换场景）
auto start_overlay(core::AppState& state, HWND target_window,
                   const utils::display::MonitorInfo& monitor_info,
                   bool freeze_after_first_frame = false) -> std::expected<void, std::string>;

// 停止叠加层。
// restore_target_window 为 true 时，将目标窗口恢复回展示屏；
// restore_virtual_display 为 false 时保留虚拟屏当前模式，交由调用方在迁回窗口后再恢复。
auto stop_overlay(core::AppState& state, bool restore_target_window = true,
                  bool restore_virtual_display = true) -> void;

// 冻结叠加层（保持当前帧，停止处理新帧）
auto freeze_overlay(core::AppState& state) -> void;

// 解冻叠加层（恢复处理新帧）
auto unfreeze_overlay(core::AppState& state) -> void;

// 设置黑边模式
auto set_letterbox_mode(core::AppState& state, bool enabled) -> void;

// 清理资源
auto cleanup_overlay(core::AppState& state) -> void;

}  // namespace features::overlay
