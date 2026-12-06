#include "features/overlay/modes/virtual_display/cursor_ops.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "features/overlay/geometry.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::modes::virtual_display::cursor_ops {

namespace {

constexpr int kCenterLockClipMaxExtentPx = 64;

}  // namespace

auto is_any_mouse_button_down() -> bool {
  return ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
         ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) ||
         ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
}

auto is_system_cursor_showing() -> bool {
  CURSORINFO ci{};
  ci.cbSize = sizeof(ci);
  return GetCursorInfo(&ci) && ((ci.flags & CURSOR_SHOWING) != 0);
}

auto is_center_locked_camera(const RECT& game_rect) -> bool {
  RECT clip{};
  if (!GetClipCursor(&clip)) {
    return false;
  }
  const LONG clip_w = clip.right - clip.left;
  const LONG clip_h = clip.bottom - clip.top;
  if (clip_w <= 0 || clip_h <= 0 || clip_w > kCenterLockClipMaxExtentPx ||
      clip_h > kCenterLockClipMaxExtentPx) {
    return false;
  }
  return clip.left >= game_rect.left && clip.right <= game_rect.right &&
         clip.top >= game_rect.top && clip.bottom <= game_rect.bottom;
}

auto is_menu_mode_active() -> bool {
  GUITHREADINFO info{};
  info.cbSize = sizeof(info);
  if (!GetGUIThreadInfo(0, &info)) {
    return false;
  }
  return (info.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE)) != 0;
}

auto restore_game_clip_cursor(VirtualDisplaySession& vd, bool force) -> void {
  if (!force && !vd.applied_clip_rect) {
    return;
  }

  if (!force) {
    RECT cur_clip{};
    // 若期间有其他程序改写了 ClipCursor，尊重外部状态不强行覆盖。
    if (GetClipCursor(&cur_clip) && !geometry::rects_equal(cur_clip, vd.last_real_clip_rect)) {
      vd.applied_clip_rect.reset();
      vd.last_real_clip_rect = {};
      return;
    }
  }

  ClipCursor(nullptr);
  vd.applied_clip_rect.reset();
  vd.last_real_clip_rect = {};
}

auto apply_game_clip_cursor(VirtualDisplaySession& vd, const RECT& game_rect) -> void {
  if (is_center_locked_camera(game_rect)) {
    vd.applied_clip_rect.reset();
    vd.last_real_clip_rect = {};
    return;
  }

  RECT cur_clip{};
  if (vd.applied_clip_rect && geometry::rects_equal(*vd.applied_clip_rect, game_rect) &&
      GetClipCursor(&cur_clip) && geometry::rects_equal(cur_clip, vd.last_real_clip_rect)) {
    return;
  }

  if (ClipCursor(&game_rect)) {
    vd.applied_clip_rect = game_rect;
    GetClipCursor(&vd.last_real_clip_rect);
  }
}

auto reliable_set_cursor_pos(VirtualDisplaySession& vd, const POINT& target_pt,
                             const RECT* final_clip) -> void {
  RECT pin_rect{target_pt.x, target_pt.y, target_pt.x + 1, target_pt.y + 1};
  ClipCursor(&pin_rect);
  SetCursorPos(target_pt.x, target_pt.y);
  Sleep(8);

  if (final_clip) {
    if (ClipCursor(final_clip)) {
      vd.applied_clip_rect = *final_clip;
      GetClipCursor(&vd.last_real_clip_rect);
      return;
    }
  }

  ClipCursor(nullptr);
  vd.applied_clip_rect.reset();
  vd.last_real_clip_rect = {};
}

auto restore_cursor_speed(VirtualDisplaySession& vd) -> void {
  if (vd.saved_cursor_speed) {
    if (!SystemParametersInfoW(
            SPI_SETMOUSESPEED, 0,
            reinterpret_cast<PVOID>(static_cast<intptr_t>(*vd.saved_cursor_speed)), 0)) {
      Logger().warn("Failed to restore system cursor speed to {}", *vd.saved_cursor_speed);
    }
    vd.saved_cursor_speed.reset();
  }
  vd.applied_cursor_speed = 0;
  vd.last_cursor_speed_src_size = {};
  vd.last_cursor_speed_dest_size = {};
}

auto adjust_cursor_speed(VirtualDisplaySession& vd, const RECT& game_rect, const RECT& content_rect)
    -> void {
  const SIZE src_size{game_rect.right - game_rect.left, game_rect.bottom - game_rect.top};
  const SIZE dest_size{content_rect.right - content_rect.left,
                       content_rect.bottom - content_rect.top};
  if (src_size.cx <= 0 || src_size.cy <= 0 || dest_size.cx <= 0 || dest_size.cy <= 0) {
    return;
  }

  if (vd.last_cursor_speed_src_size.cx == src_size.cx &&
      vd.last_cursor_speed_src_size.cy == src_size.cy &&
      vd.last_cursor_speed_dest_size.cx == dest_size.cx &&
      vd.last_cursor_speed_dest_size.cy == dest_size.cy) {
    return;
  }

  const double scale = (static_cast<double>(dest_size.cx) / src_size.cx +
                        static_cast<double>(dest_size.cy) / src_size.cy) /
                       2.0;
  if (scale <= 0.0 || std::abs(scale - 1.0) < 0.01) {
    restore_cursor_speed(vd);
    vd.last_cursor_speed_src_size = src_size;
    vd.last_cursor_speed_dest_size = dest_size;
    return;
  }

  int origin_speed = 0;
  if (vd.saved_cursor_speed) {
    origin_speed = *vd.saved_cursor_speed;
  } else {
    if (!SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &origin_speed, 0)) {
      Logger().warn("Failed to query system cursor speed");
      return;
    }
    origin_speed = std::clamp(origin_speed, 1, 20);
  }

  // 默认按开启鼠标加速处理，仅在查询成功且明确关闭时走非线性倍率表。
  bool is_mouse_accel_on = true;
  if (std::array<INT, 3> mouse_params{};
      SystemParametersInfoW(SPI_GETMOUSE, 0, mouse_params.data(), 0)) {
    is_mouse_accel_on = (mouse_params[2] != 0);
  }

  int new_speed = origin_speed;
  if (is_mouse_accel_on) {
    new_speed = std::clamp(static_cast<int>(std::lround(origin_speed / scale)), 1, 20);
  } else {
    constexpr std::array<double, 20> kWindowsMouseSensitivities = {
        0.03125, 0.0625, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0,
        1.25,    1.5,    1.75,  2.0,  2.25,  2.5, 2.75,  3.0,  3.25,  3.5,
    };
    const double target_sensitivity =
        kWindowsMouseSensitivities[static_cast<size_t>(origin_speed - 1)] / scale;
    auto it = std::lower_bound(kWindowsMouseSensitivities.begin(), kWindowsMouseSensitivities.end(),
                               target_sensitivity - 1e-6);
    if (it == kWindowsMouseSensitivities.end()) {
      new_speed = 20;
    } else {
      new_speed = static_cast<int>(it - kWindowsMouseSensitivities.begin()) + 1;
      if (it != kWindowsMouseSensitivities.begin() &&
          std::abs(*it - target_sensitivity) > std::abs(*(it - 1) - target_sensitivity)) {
        --new_speed;
      }
    }
  }

  vd.last_cursor_speed_src_size = src_size;
  vd.last_cursor_speed_dest_size = dest_size;

  if (vd.saved_cursor_speed && vd.applied_cursor_speed == new_speed) {
    return;
  }
  if (!vd.saved_cursor_speed && new_speed == origin_speed) {
    return;
  }

  if (SystemParametersInfoW(SPI_SETMOUSESPEED, 0,
                            reinterpret_cast<PVOID>(static_cast<intptr_t>(new_speed)), 0)) {
    if (!vd.saved_cursor_speed) {
      vd.saved_cursor_speed = origin_speed;
    }
    vd.applied_cursor_speed = new_speed;
  } else {
    Logger().warn("Failed to set system cursor speed to {}", new_speed);
  }
}

}  // namespace features::overlay::modes::virtual_display::cursor_ops
