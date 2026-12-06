#pragma once

#include "vendor/std.hpp"

#include "core/state/app_state.hpp"
#include "utils/display/display.hpp"

namespace features::overlay::modes::virtual_display::display {

// 确保虚拟显示器可用、与展示屏不同，且分辨率/方向足以容纳目标游戏尺寸。
// 首次切换前的原始模式保存在 OverlayState::virtual_display_env 中，供退出时恢复。
auto prepare_for_size(core::AppState& state, const utils::display::MonitorInfo& viewing_monitor,
                      int required_width, int required_height)
    -> std::expected<utils::display::MonitorInfo, std::string>;

// 恢复本会话修改过的虚拟显示器模式快照
auto restore_if_needed(core::AppState& state) -> void;

// 手动关闭虚拟屏叠加层时，将游戏窗口从虚拟屏安全迁回物理展示屏（含跨 DPI 防塌陷处理）
auto restore_game_window_to_viewing_monitor(core::AppState& state) -> void;

}  // namespace features::overlay::modes::virtual_display::display
