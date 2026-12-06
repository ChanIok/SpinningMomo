#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "features/overlay/types.hpp"

namespace features::overlay::modes::virtual_display::cursor_ops {

auto is_any_mouse_button_down() -> bool;

auto is_system_cursor_showing() -> bool;

// 检测游戏是否正处于 3D 中心锁视角（小范围 ClipCursor）
auto is_center_locked_camera(const RECT& game_rect) -> bool;

auto is_menu_mode_active() -> bool;

// 将 ClipCursor 施加到虚拟屏游戏客户区（不覆盖游戏的中心锁视角，无变化时零系统调用）
auto apply_game_clip_cursor(VirtualDisplaySession& vd, const RECT& game_rect) -> void;

// 还原我们施加过的 ClipCursor（force=false 时若外部已修改则不强行覆盖）
auto restore_game_clip_cursor(VirtualDisplaySession& vd, bool force = false) -> void;

// 用 1x1 ClipCursor 钉住目标点并等待输入队列排空，避免跨屏/高回报率鼠标弹回，再切到最终裁剪区。
auto reliable_set_cursor_pos(VirtualDisplaySession& vd, const POINT& target_pt,
                             const RECT* final_clip) -> void;

// 按虚拟屏游戏尺寸到物理展示屏内容区的缩放比反向补偿 Windows 指针速度（不写注册表）
auto adjust_cursor_speed(VirtualDisplaySession& vd, const RECT& game_rect, const RECT& content_rect)
    -> void;

// 还原系统原始鼠标速度
auto restore_cursor_speed(VirtualDisplaySession& vd) -> void;

}  // namespace features::overlay::modes::virtual_display::cursor_ops
