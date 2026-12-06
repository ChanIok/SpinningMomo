#include "features/overlay/modes/virtual_display/cursor_router.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/host/renderer.hpp"
#include "features/overlay/modes/virtual_display/cursor_ops.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "ui/floating_window/state.hpp"

namespace features::overlay::modes::virtual_display::cursor_router {

namespace {

constexpr int kFloatingWindowExitHysteresisPx = 4;
constexpr int kEdgePinTolerancePx = 1;
constexpr int kEdgeExitRawThreshold = 12;
constexpr int kEdgeExitOffsetPx = 2;

auto reset_edge_push(VirtualDisplaySession& vd) -> void {
  vd.edge_push_left = 0;
  vd.edge_push_right = 0;
  vd.edge_push_top = 0;
  vd.edge_push_bottom = 0;
}

auto get_visible_floating_window_rect(const core::AppState& state) -> std::optional<RECT> {
  if (!state.floating_window || !state.floating_window->window.is_visible) {
    return std::nullopt;
  }
  HWND fw_hwnd = state.floating_window->window.hwnd;
  if (!fw_hwnd || !IsWindowVisible(fw_hwnd)) {
    return std::nullopt;
  }
  RECT fw_rect{};
  if (!GetWindowRect(fw_hwnd, &fw_rect)) {
    return std::nullopt;
  }
  return fw_rect;
}

auto is_point_on_physical_monitor(const OverlayState& overlay_state, const POINT& pt) -> bool {
  if (!MonitorFromPoint(pt, MONITOR_DEFAULTTONULL)) {
    return false;
  }
  return !geometry::is_point_in_rect(pt,
                                     overlay_state.virtual_display_env.monitor_info.monitor_rect);
}

auto try_compute_edge_exit_point(const OverlayState& overlay_state, const POINT& raw_cur_pos,
                                 const RECT& game_rect, const RECT& content_rect,
                                 const POINT& mapped_p, bool on_virtual_monitor)
    -> std::optional<POINT> {
  const auto& vd = overlay_state.session.virtual_display;
  const bool pushed_left = (on_virtual_monitor && raw_cur_pos.x < game_rect.left) ||
                           (raw_cur_pos.x <= game_rect.left + kEdgePinTolerancePx &&
                            vd.edge_push_left >= kEdgeExitRawThreshold);
  const bool pushed_right = (on_virtual_monitor && raw_cur_pos.x >= game_rect.right) ||
                            (raw_cur_pos.x >= game_rect.right - 1 - kEdgePinTolerancePx &&
                             vd.edge_push_right >= kEdgeExitRawThreshold);
  const bool pushed_top = (on_virtual_monitor && raw_cur_pos.y < game_rect.top) ||
                          (raw_cur_pos.y <= game_rect.top + kEdgePinTolerancePx &&
                           vd.edge_push_top >= kEdgeExitRawThreshold);
  const bool pushed_bottom = (on_virtual_monitor && raw_cur_pos.y >= game_rect.bottom) ||
                             (raw_cur_pos.y >= game_rect.bottom - 1 - kEdgePinTolerancePx &&
                              vd.edge_push_bottom >= kEdgeExitRawThreshold);

  if (!pushed_left && !pushed_right && !pushed_top && !pushed_bottom) {
    return std::nullopt;
  }

  POINT candidate = mapped_p;
  if (pushed_left) {
    candidate.x = content_rect.left - kEdgeExitOffsetPx;
  } else if (pushed_right) {
    candidate.x = content_rect.right + kEdgeExitOffsetPx - 1;
  }
  if (pushed_top) {
    candidate.y = content_rect.top - kEdgeExitOffsetPx;
  } else if (pushed_bottom) {
    candidate.y = content_rect.bottom + kEdgeExitOffsetPx - 1;
  }

  if (is_point_on_physical_monitor(overlay_state, candidate)) {
    return candidate;
  }

  // 对角贴边时（例如顶边无屏但侧边有物理留白），回退检查单轴外侧避免卡角。
  if ((pushed_left || pushed_right) && (pushed_top || pushed_bottom)) {
    POINT horiz{candidate.x, mapped_p.y};
    if (is_point_on_physical_monitor(overlay_state, horiz)) {
      return horiz;
    }
    POINT vert{mapped_p.x, candidate.y};
    if (is_point_on_physical_monitor(overlay_state, vert)) {
      return vert;
    }
  }

  return std::nullopt;
}

auto transition_cursor_state(core::AppState& state, VirtualCursorState new_state) -> void {
  auto& session = state.overlay->session;
  auto& vd = session.virtual_display;
  const bool was_in_game = (vd.cursor_state == VirtualCursorState::InGameOnVirtual);
  const bool now_in_game = (new_state == VirtualCursorState::InGameOnVirtual);
  vd.cursor_state = new_state;
  session.draw_virtual_cursor.store(now_in_game, std::memory_order_release);
  reset_edge_push(vd);

  if (was_in_game && !now_in_game) {
    vd.last_observed_cursor_visible = false;
    vd.last_observed_cursor_handle = nullptr;
    // 离开虚拟屏交互态时同步重绘一帧，立刻擦除自绘光标，防止画面静止时残留幽灵光标。
    host::renderer::redraw_current_frame(state, true);
  }
}

auto sync_cursor_redraw(core::AppState& state) -> void {
  auto& vd = state.overlay->session.virtual_display;
  CURSORINFO ci{};
  ci.cbSize = sizeof(ci);
  const bool visible = GetCursorInfo(&ci) && ((ci.flags & CURSOR_SHOWING) != 0) && ci.hCursor;
  const HCURSOR handle = visible ? ci.hCursor : nullptr;
  const POINT pos = visible ? ci.ptScreenPos : POINT{};

  if (visible != vd.last_observed_cursor_visible || handle != vd.last_observed_cursor_handle ||
      (visible &&
       (pos.x != vd.last_observed_cursor_pos.x || pos.y != vd.last_observed_cursor_pos.y))) {
    vd.last_observed_cursor_visible = visible;
    vd.last_observed_cursor_handle = handle;
    vd.last_observed_cursor_pos = pos;
    host::renderer::redraw_current_frame(state, false);
  }
}

}  // namespace

auto on_foreground_changed(core::AppState& state, HWND fg_hwnd) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  auto& vd = session.virtual_display;

  session.worker.is_game_focused =
      (fg_hwnd == session.target_window || fg_hwnd == overlay_state.host.overlay_hwnd);

  if (fg_hwnd == session.target_window) {
    if (overlay_state.host.overlay_hwnd) {
      PostMessageW(overlay_state.host.overlay_hwnd, WM_GAME_WINDOW_FOREGROUND, 0, 0);
    }

    // 变换流程进行中游戏窗口可能尚未迁到虚拟屏，等变换结束后由轮询接管光标。
    if (session.is_transforming.load(std::memory_order_acquire)) {
      return;
    }

    auto game_rect = geometry::get_target_client_rect_screen(session.target_window);
    auto content_rect =
        geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
    POINT cur_pos{};
    if (!game_rect || !content_rect || !GetCursorPos(&cur_pos)) {
      return;
    }

    if (geometry::is_point_in_rect(cur_pos, *game_rect)) {
      cursor_ops::adjust_cursor_speed(vd, *game_rect, *content_rect);
      cursor_ops::apply_game_clip_cursor(vd, *game_rect);
      transition_cursor_state(state, VirtualCursorState::InGameOnVirtual);
      sync_cursor_redraw(state);
      return;
    }

    // 用户刚通过悬浮窗触发窗口变换/聚焦时，光标仍停在悬浮窗上，保持原生操作不抢鼠标。
    if (auto fw_rect = get_visible_floating_window_rect(state);
        fw_rect && geometry::is_point_in_rect(cur_pos, *fw_rect)) {
      cursor_ops::restore_cursor_speed(vd);
      cursor_ops::restore_game_clip_cursor(vd);
      transition_cursor_state(state, VirtualCursorState::OnViewingMonitor);
      return;
    }

    double rel_x = vd.last_relative_x;
    double rel_y = vd.last_relative_y;
    if (geometry::is_point_in_rect(cur_pos, *content_rect)) {
      std::tie(rel_x, rel_y) = geometry::point_to_relative(cur_pos, *content_rect);
    }

    const POINT target_pt = geometry::relative_to_point(rel_x, rel_y, *game_rect);
    vd.last_relative_x = rel_x;
    vd.last_relative_y = rel_y;
    cursor_ops::adjust_cursor_speed(vd, *game_rect, *content_rect);
    cursor_ops::reliable_set_cursor_pos(vd, target_pt, &(*game_rect));
    transition_cursor_state(state, VirtualCursorState::InGameOnVirtual);
    sync_cursor_redraw(state);
  } else {
    if (vd.cursor_state == VirtualCursorState::InGameOnVirtual) {
      return_cursor_to_viewing_monitor(state);
    } else {
      cursor_ops::restore_cursor_speed(vd);
      cursor_ops::restore_game_clip_cursor(vd);
    }
    transition_cursor_state(state, VirtualCursorState::Inactive);
  }
}

auto on_timer_tick(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  if (!session.running.load(std::memory_order_acquire) ||
      session.mode != OverlayMode::VirtualDisplay ||
      session.is_transforming.load(std::memory_order_acquire)) {
    return;
  }

  HWND target_window = session.target_window;
  if (!target_window || !IsWindow(target_window)) {
    return;
  }

  auto& vd = session.virtual_display;
  const HWND fg = GetForegroundWindow();
  if (fg != target_window) {
    if (vd.cursor_state == VirtualCursorState::InGameOnVirtual) {
      return_cursor_to_viewing_monitor(state);
    } else {
      cursor_ops::restore_cursor_speed(vd);
      cursor_ops::restore_game_clip_cursor(vd);
    }
    transition_cursor_state(state, VirtualCursorState::Inactive);
    session.worker.is_game_focused = false;
    return;
  }

  if (vd.cursor_state == VirtualCursorState::Inactive) {
    on_foreground_changed(state, target_window);
    return;
  }

  auto game_rect = geometry::get_target_client_rect_screen(target_window);
  auto content_rect =
      geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
  POINT cur_pos{};
  if (!game_rect || !content_rect || !GetCursorPos(&cur_pos)) {
    return;
  }

  if (vd.cursor_state == VirtualCursorState::InGameOnVirtual) {
    cursor_ops::adjust_cursor_speed(vd, *game_rect, *content_rect);

    const POINT raw_cur_pos = cur_pos;
    const bool inside_game = geometry::is_point_in_rect(raw_cur_pos, *game_rect);
    const bool on_virtual_monitor = geometry::is_point_in_rect(
        raw_cur_pos, overlay_state.virtual_display_env.monitor_info.monitor_rect);

    // 若外部异常将光标带离虚拟屏（非正常跨边），不要误把另一屏坐标当作越过某条边界。
    if (!inside_game && !on_virtual_monitor) {
      cursor_ops::restore_cursor_speed(vd);
      cursor_ops::restore_game_clip_cursor(vd);
      transition_cursor_state(state, VirtualCursorState::OnViewingMonitor);
      return;
    }

    if (inside_game) {
      auto [rel_x, rel_y] = geometry::point_to_relative(raw_cur_pos, *game_rect);
      vd.last_relative_x = rel_x;
      vd.last_relative_y = rel_y;
    }

    // 游戏隐藏光标（3D 视角锁定/自由漫游）或按住鼠标键期间禁止跨边/浮窗交接，防误触。
    const bool can_handoff = !cursor_ops::is_any_mouse_button_down() &&
                             cursor_ops::is_system_cursor_showing() &&
                             !cursor_ops::is_center_locked_camera(*game_rect);
    if (can_handoff) {
      const POINT mapped_p =
          geometry::relative_to_point(vd.last_relative_x, vd.last_relative_y, *content_rect);

      // 优先检查是否跨过游戏画面边界进入物理屏留白/相邻物理屏。
      if (auto exit_pt = try_compute_edge_exit_point(overlay_state, raw_cur_pos, *game_rect,
                                                     *content_rect, mapped_p, on_virtual_monitor)) {
        cursor_ops::restore_cursor_speed(vd);
        cursor_ops::reliable_set_cursor_pos(vd, *exit_pt, nullptr);
        transition_cursor_state(state, VirtualCursorState::OnViewingMonitor);
        return;
      }

      // 若已达阈值但外侧无物理屏，清空累计推力避免后续每个 WM_INPUT 包都重复触发检测。
      if (vd.edge_push_left >= kEdgeExitRawThreshold ||
          vd.edge_push_right >= kEdgeExitRawThreshold ||
          vd.edge_push_top >= kEdgeExitRawThreshold ||
          vd.edge_push_bottom >= kEdgeExitRawThreshold) {
        reset_edge_push(vd);
      }

      // 浮窗叠在游戏画面内部时，滑入浮窗区域直接无感交接。
      if (auto fw_rect = get_visible_floating_window_rect(state);
          fw_rect && geometry::is_point_in_rect(mapped_p, *fw_rect)) {
        cursor_ops::restore_cursor_speed(vd);
        cursor_ops::reliable_set_cursor_pos(vd, mapped_p, nullptr);
        transition_cursor_state(state, VirtualCursorState::OnViewingMonitor);
        return;
      }
    } else {
      reset_edge_push(vd);
    }

    cursor_ops::apply_game_clip_cursor(vd, *game_rect);
    sync_cursor_redraw(state);
    return;
  }

  if (vd.cursor_state == VirtualCursorState::OnViewingMonitor) {
    // 拖拽浮窗、点击控件或打开右键菜单期间绝不打断。
    if (cursor_ops::is_any_mouse_button_down() || cursor_ops::is_menu_mode_active()) {
      return;
    }

    auto fw_rect = get_visible_floating_window_rect(state);
    const bool still_on_floating =
        fw_rect && geometry::is_point_in_rect(cur_pos, *fw_rect, kFloatingWindowExitHysteresisPx);
    const HWND overlay_hwnd = overlay_state.host.overlay_hwnd;
    const bool overlay_unoccluded = overlay_hwnd && (WindowFromPoint(cur_pos) == overlay_hwnd);
    if (!still_on_floating && geometry::is_point_in_rect(cur_pos, *content_rect) &&
        overlay_unoccluded) {
      auto [rel_x, rel_y] = geometry::point_to_relative(cur_pos, *content_rect);
      vd.last_relative_x = rel_x;
      vd.last_relative_y = rel_y;
      const POINT mapped_v = geometry::relative_to_point(rel_x, rel_y, *game_rect);
      cursor_ops::adjust_cursor_speed(vd, *game_rect, *content_rect);
      cursor_ops::reliable_set_cursor_pos(vd, mapped_v, &(*game_rect));
      transition_cursor_state(state, VirtualCursorState::InGameOnVirtual);
      sync_cursor_redraw(state);
    }
  }
}

auto on_raw_mouse_input(core::AppState& state, HRAWINPUT raw_input) -> void {
  auto& session = state.overlay->session;
  if (!raw_input || !session.running.load(std::memory_order_acquire) ||
      session.mode != OverlayMode::VirtualDisplay ||
      session.is_transforming.load(std::memory_order_acquire) ||
      session.virtual_display.cursor_state != VirtualCursorState::InGameOnVirtual) {
    return;
  }

  RAWINPUT raw{};
  UINT size = sizeof(raw);
  if (GetRawInputData(raw_input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) ==
      static_cast<UINT>(-1)) {
    return;
  }
  if (raw.header.dwType != RIM_TYPEMOUSE || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
    return;
  }

  const LONG dx = raw.data.mouse.lLastX;
  const LONG dy = raw.data.mouse.lLastY;
  if (dx == 0 && dy == 0) {
    return;
  }

  auto& vd = session.virtual_display;
  if (cursor_ops::is_any_mouse_button_down() || !cursor_ops::is_system_cursor_showing()) {
    reset_edge_push(vd);
    return;
  }

  auto game_rect = geometry::get_target_client_rect_screen(session.target_window);
  POINT cur_pos{};
  if (!game_rect || !GetCursorPos(&cur_pos)) {
    return;
  }

  if (cur_pos.x <= game_rect->left + kEdgePinTolerancePx) {
    vd.edge_push_left = (dx < 0) ? (vd.edge_push_left + static_cast<int>(-dx)) : 0;
  } else {
    vd.edge_push_left = 0;
  }

  if (cur_pos.x >= game_rect->right - 1 - kEdgePinTolerancePx) {
    vd.edge_push_right = (dx > 0) ? (vd.edge_push_right + static_cast<int>(dx)) : 0;
  } else {
    vd.edge_push_right = 0;
  }

  if (cur_pos.y <= game_rect->top + kEdgePinTolerancePx) {
    vd.edge_push_top = (dy < 0) ? (vd.edge_push_top + static_cast<int>(-dy)) : 0;
  } else {
    vd.edge_push_top = 0;
  }

  if (cur_pos.y >= game_rect->bottom - 1 - kEdgePinTolerancePx) {
    vd.edge_push_bottom = (dy > 0) ? (vd.edge_push_bottom + static_cast<int>(dy)) : 0;
  } else {
    vd.edge_push_bottom = 0;
  }

  if (vd.edge_push_left >= kEdgeExitRawThreshold || vd.edge_push_right >= kEdgeExitRawThreshold ||
      vd.edge_push_top >= kEdgeExitRawThreshold || vd.edge_push_bottom >= kEdgeExitRawThreshold) {
    on_timer_tick(state);
  }
}

auto on_floating_window_shown(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  if (!session.running.load(std::memory_order_acquire) ||
      session.mode != OverlayMode::VirtualDisplay ||
      session.is_transforming.load(std::memory_order_acquire) ||
      session.virtual_display.cursor_state != VirtualCursorState::InGameOnVirtual) {
    return;
  }

  auto fw_rect = get_visible_floating_window_rect(state);
  auto content_rect =
      geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
  if (!fw_rect || !content_rect) {
    return;
  }

  // 若浮窗位于游戏画面内容区外（如竖屏侧边留白），呼出时直接把真光标交接到浮窗中心。
  RECT intersection{};
  if (!IntersectRect(&intersection, &(*fw_rect), &(*content_rect))) {
    const LONG center_x = (fw_rect->left + fw_rect->right) / 2;
    const LONG center_y = (fw_rect->top + fw_rect->bottom) / 2;
    cursor_ops::restore_cursor_speed(session.virtual_display);
    cursor_ops::reliable_set_cursor_pos(session.virtual_display, POINT{center_x, center_y},
                                        nullptr);
    transition_cursor_state(state, VirtualCursorState::OnViewingMonitor);
  }
}

auto on_overlay_click(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  if (session.is_transforming.load(std::memory_order_acquire)) {
    return;
  }

  HWND target = session.target_window;
  auto content_rect =
      geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
  POINT cur_pos{};
  if (target && IsWindow(target) && content_rect && GetCursorPos(&cur_pos) &&
      geometry::is_point_in_rect(cur_pos, *content_rect)) {
    // 仅激活游戏窗口，由 worker 线程的 on_foreground_changed 基于点击位置统一瞬移光标，
    // 避免跨线程重复移光标与输入队列弹回。
    SetForegroundWindow(target);
  }
}

auto return_cursor_to_viewing_monitor(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  auto& vd = session.virtual_display;
  cursor_ops::restore_cursor_speed(vd);

  auto content_rect =
      geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
  if (!content_rect) {
    cursor_ops::restore_game_clip_cursor(vd, true);
    return;
  }

  POINT cur_pos{};
  if (!GetCursorPos(&cur_pos)) {
    cursor_ops::restore_game_clip_cursor(vd, true);
    return;
  }

  if (auto game_rect = geometry::get_target_client_rect_screen(session.target_window);
      game_rect && geometry::is_point_in_rect(cur_pos, *game_rect)) {
    auto [rel_x, rel_y] = geometry::point_to_relative(cur_pos, *game_rect);
    vd.last_relative_x = rel_x;
    vd.last_relative_y = rel_y;
    const POINT mapped = geometry::relative_to_point(rel_x, rel_y, *content_rect);
    cursor_ops::reliable_set_cursor_pos(vd, mapped, nullptr);
    return;
  }

  // 目标窗口已销毁但光标仍滞留在虚拟屏时，按上次相对位置把鼠标救回物理展示屏。
  if (geometry::is_point_in_rect(cur_pos,
                                 overlay_state.virtual_display_env.monitor_info.monitor_rect)) {
    const POINT mapped =
        geometry::relative_to_point(vd.last_relative_x, vd.last_relative_y, *content_rect);
    cursor_ops::reliable_set_cursor_pos(vd, mapped, nullptr);
    return;
  }

  cursor_ops::restore_game_clip_cursor(vd);
}

auto cleanup(core::AppState& state) -> void {
  auto& vd = state.overlay->session.virtual_display;
  cursor_ops::restore_cursor_speed(vd);
  cursor_ops::restore_game_clip_cursor(vd);
}

}  // namespace features::overlay::modes::virtual_display::cursor_router
