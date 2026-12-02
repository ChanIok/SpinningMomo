#include "features/overlay/interaction.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/dwmapi.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/capture.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/overlay.hpp"
#include "features/overlay/rendering.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "features/overlay/window.hpp"
#include "ui/floating_window/state.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::interaction {

namespace {

constexpr int kFloatingWindowExitHysteresisPx = 4;
constexpr int kCenterLockClipMaxExtentPx = 64;
constexpr int kEdgePinTolerancePx = 1;
constexpr int kEdgeExitRawThreshold = 12;
constexpr int kEdgeExitOffsetPx = 2;

auto is_point_in_rect(const POINT& pt, const RECT& rect, int expand = 0) -> bool {
  return pt.x >= rect.left - expand && pt.x < rect.right + expand && pt.y >= rect.top - expand &&
         pt.y < rect.bottom + expand;
}

auto get_overlay_content_rect(const OverlayState& overlay_state) -> std::optional<RECT> {
  const auto& w = overlay_state.window;
  if (w.screen_width <= 0 || w.screen_height <= 0 || w.window_width <= 0 || w.window_height <= 0) {
    return std::nullopt;
  }

  if (w.use_letterbox_mode && w.cached_game_width > 0 && w.cached_game_height > 0) {
    auto [content_left, content_top, content_width, content_height] =
        geometry::calculate_letterbox_area(w.screen_width, w.screen_height, w.cached_game_width,
                                           w.cached_game_height);
    if (content_width <= 0 || content_height <= 0) {
      return std::nullopt;
    }
    return RECT{
        .left = w.screen_left + content_left,
        .top = w.screen_top + content_top,
        .right = w.screen_left + content_left + content_width,
        .bottom = w.screen_top + content_top + content_height,
    };
  }

  const int overlay_left = w.screen_left + (w.screen_width - w.window_width) / 2;
  const int overlay_top = w.screen_top + (w.screen_height - w.window_height) / 2;
  return RECT{
      .left = overlay_left,
      .top = overlay_top,
      .right = overlay_left + w.window_width,
      .bottom = overlay_top + w.window_height,
  };
}

auto get_target_client_rect_screen(HWND target_window) -> std::optional<RECT> {
  if (!target_window || !IsWindow(target_window)) {
    return std::nullopt;
  }

  RECT client_rect{};
  if (!GetClientRect(target_window, &client_rect)) {
    return std::nullopt;
  }

  POINT top_left{client_rect.left, client_rect.top};
  POINT bottom_right{client_rect.right, client_rect.bottom};
  if (!ClientToScreen(target_window, &top_left) || !ClientToScreen(target_window, &bottom_right)) {
    return std::nullopt;
  }

  if (bottom_right.x <= top_left.x || bottom_right.y <= top_left.y) {
    return std::nullopt;
  }

  return RECT{
      .left = top_left.x,
      .top = top_left.y,
      .right = bottom_right.x,
      .bottom = bottom_right.y,
  };
}

auto point_to_relative(const POINT& pt, const RECT& rect) -> std::pair<double, double> {
  const LONG width = rect.right - rect.left;
  const LONG height = rect.bottom - rect.top;
  const double rel_x =
      (width > 1) ? std::clamp((pt.x - rect.left) / static_cast<double>(width - 1), 0.0, 1.0) : 0.5;
  const double rel_y =
      (height > 1) ? std::clamp((pt.y - rect.top) / static_cast<double>(height - 1), 0.0, 1.0)
                   : 0.5;
  return {rel_x, rel_y};
}

auto relative_to_point(double rel_x, double rel_y, const RECT& rect) -> POINT {
  const LONG width = std::max<LONG>(1, rect.right - rect.left);
  const LONG height = std::max<LONG>(1, rect.bottom - rect.top);
  const LONG x =
      rect.left + static_cast<LONG>(std::lround(std::clamp(rel_x, 0.0, 1.0) * (width - 1)));
  const LONG y =
      rect.top + static_cast<LONG>(std::lround(std::clamp(rel_y, 0.0, 1.0) * (height - 1)));
  return POINT{x, y};
}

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

auto rects_equal(const RECT& a, const RECT& b) -> bool {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

auto restore_game_clip_cursor(OverlayState& overlay_state, bool force = false) -> void {
  auto& vd = overlay_state.virtual_display;
  if (!force && !vd.applied_clip_rect) {
    return;
  }

  if (!force) {
    RECT cur_clip{};
    // 若期间有其他程序改写了 ClipCursor，尊重外部状态不强行覆盖。
    if (GetClipCursor(&cur_clip) && !rects_equal(cur_clip, vd.last_real_clip_rect)) {
      vd.applied_clip_rect.reset();
      vd.last_real_clip_rect = {};
      return;
    }
  }

  ClipCursor(nullptr);
  vd.applied_clip_rect.reset();
  vd.last_real_clip_rect = {};
}

// 仅在游戏客户区变化或外部清除了我们的裁剪区时更新 ClipCursor，
// 避免每帧重复调用触发多余 WM_MOUSEMOVE（同时绝不覆盖游戏的中心锁视角 ClipCursor）。
auto apply_game_clip_cursor(OverlayState& overlay_state, const RECT& game_rect) -> void {
  auto& vd = overlay_state.virtual_display;
  if (is_center_locked_camera(game_rect)) {
    vd.applied_clip_rect.reset();
    vd.last_real_clip_rect = {};
    return;
  }

  RECT cur_clip{};
  if (vd.applied_clip_rect && rects_equal(*vd.applied_clip_rect, game_rect) &&
      GetClipCursor(&cur_clip) && rects_equal(cur_clip, vd.last_real_clip_rect)) {
    return;
  }

  if (ClipCursor(&game_rect)) {
    vd.applied_clip_rect = game_rect;
    GetClipCursor(&vd.last_real_clip_rect);
  }
}

// 参照 Magpie CursorManager::_ReliableSetCursorPos：
// 单次 SetCursorPos 跨屏或遇高回报率鼠标在途输入队列时容易被弹回或跨 DPI 落偏；
// 先用 1x1 ClipCursor 钉住目标点并等待输入队列排空，再切换到最终裁剪区（nullptr 表示解除裁剪）。
auto reliable_set_cursor_pos(OverlayState& overlay_state, const POINT& target_pt,
                             const RECT* final_clip) -> void {
  RECT pin_rect{target_pt.x, target_pt.y, target_pt.x + 1, target_pt.y + 1};
  ClipCursor(&pin_rect);
  SetCursorPos(target_pt.x, target_pt.y);
  Sleep(8);

  auto& vd = overlay_state.virtual_display;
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

auto restore_virtual_cursor_speed(OverlayState& overlay_state) -> void {
  auto& vd = overlay_state.virtual_display;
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

// 虚拟屏高分辨率缩小到物理展示屏后，按 dest/src 缩放比反向补偿 Windows 指针速度（不写注册表）。
auto adjust_virtual_cursor_speed(OverlayState& overlay_state, const RECT& game_rect,
                                 const RECT& content_rect) -> void {
  auto& vd = overlay_state.virtual_display;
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
    restore_virtual_cursor_speed(overlay_state);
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

auto reset_edge_push(VirtualDisplayState& vd) -> void {
  vd.edge_push_left = 0;
  vd.edge_push_right = 0;
  vd.edge_push_top = 0;
  vd.edge_push_bottom = 0;
}

auto is_point_on_physical_monitor(const OverlayState& overlay_state, const POINT& pt) -> bool {
  if (!MonitorFromPoint(pt, MONITOR_DEFAULTTONULL)) {
    return false;
  }
  return !is_point_in_rect(pt, overlay_state.virtual_display.monitor_info.monitor_rect);
}

auto try_compute_edge_exit_point(const OverlayState& overlay_state, const POINT& raw_cur_pos,
                                 const RECT& game_rect, const RECT& content_rect,
                                 const POINT& mapped_p, bool on_virtual_monitor)
    -> std::optional<POINT> {
  const auto& vd = overlay_state.virtual_display;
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

auto set_virtual_cursor_state(core::AppState& state, VirtualCursorState new_state) -> void {
  auto& vd = state.overlay->virtual_display;
  const bool was_in_game = (vd.cursor_state == VirtualCursorState::InGameOnVirtual);
  const bool now_in_game = (new_state == VirtualCursorState::InGameOnVirtual);
  vd.cursor_state = new_state;
  vd.draw_cursor.store(now_in_game, std::memory_order_release);
  reset_edge_push(vd);

  if (was_in_game && !now_in_game) {
    vd.last_observed_cursor_visible = false;
    vd.last_observed_cursor_handle = nullptr;
    // 离开虚拟屏交互态时同步重绘一帧，立刻擦除自绘光标，防止画面静止时残留幽灵光标。
    rendering::redraw_current_frame(state, true);
  }
}

auto sync_virtual_cursor_redraw(core::AppState& state) -> void {
  auto& vd = state.overlay->virtual_display;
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
    rendering::redraw_current_frame(state, false);
  }
}

}  // namespace

// 全局状态指针，用于钩子回调
core::AppState* g_app_state = nullptr;

// 窗口事件钩子过程。
// 这里故意不直接操作 overlay 状态，而是把事件转成窗口消息。
// 原因是 WinEventHook 回调运行在系统回调上下文里，逻辑越轻越安全；
// 真正的状态切换统一交给 overlay 自己的消息处理函数完成。
void CALLBACK win_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                             LONG idChild, DWORD idEventThread, DWORD dwmsEventTime) {
  if (!g_app_state) {
    return;
  }

  auto& overlay_state = *g_app_state->overlay;

  // 前台切换事件仍然沿用旧路径：先投递到 timer_window，
  // 再由 window manager 线程更新焦点状态和窗口层级。
  if (event == EVENT_SYSTEM_FOREGROUND) {
    if (overlay_state.window.timer_window) {
      PostMessage(overlay_state.window.timer_window, WM_WINDOW_EVENT, static_cast<WPARAM>(event),
                  reinterpret_cast<LPARAM>(hwnd));
    }
    return;
  }

  // 目标窗口被销毁时，不在 hook 回调里直接 stop_overlay()。
  // 而是通知 overlay 窗口自己处理，避免在回调线程里做复杂停机。
  if (event == EVENT_OBJECT_DESTROY && hwnd == overlay_state.window.target_window &&
      idObject == OBJID_WINDOW && idChild == CHILDID_SELF && overlay_state.window.overlay_hwnd) {
    PostMessage(overlay_state.window.overlay_hwnd, WM_TARGET_WINDOW_DESTROYED, 0, 0);
  }
}

// 统一维护 overlay 的“当前是否由游戏/overlay 持有焦点”状态。
// 启动时和前台切换时都走这里，避免 direct-start 与 transform-start 行为不一致。
auto update_focus_state(core::AppState& state, HWND hwnd) -> void {
  auto& overlay_state = *state.overlay;
  bool is_game_or_overlay =
      (hwnd == overlay_state.window.target_window || hwnd == overlay_state.window.overlay_hwnd);

  overlay_state.interaction.is_game_focused = is_game_or_overlay;

  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    if (hwnd == overlay_state.window.target_window) {
      if (overlay_state.window.overlay_hwnd) {
        PostMessage(overlay_state.window.overlay_hwnd, WM_GAME_WINDOW_FOREGROUND, 0, 0);
      }

      // 变换流程进行中游戏窗口可能尚未迁到虚拟屏，等变换结束后由轮询接管光标。
      if (overlay_state.is_transforming.load(std::memory_order_acquire)) {
        return;
      }

      auto game_rect = get_target_client_rect_screen(overlay_state.window.target_window);
      auto content_rect = get_overlay_content_rect(overlay_state);
      POINT cur_pos{};
      if (!game_rect || !content_rect || !GetCursorPos(&cur_pos)) {
        return;
      }

      if (is_point_in_rect(cur_pos, *game_rect)) {
        adjust_virtual_cursor_speed(overlay_state, *game_rect, *content_rect);
        apply_game_clip_cursor(overlay_state, *game_rect);
        set_virtual_cursor_state(state, VirtualCursorState::InGameOnVirtual);
        sync_virtual_cursor_redraw(state);
        return;
      }

      // 用户刚通过悬浮窗触发窗口变换/聚焦时，光标仍停在悬浮窗上，保持原生操作不抢鼠标。
      if (auto fw_rect = get_visible_floating_window_rect(state);
          fw_rect && is_point_in_rect(cur_pos, *fw_rect)) {
        restore_virtual_cursor_speed(overlay_state);
        restore_game_clip_cursor(overlay_state);
        set_virtual_cursor_state(state, VirtualCursorState::OnViewingMonitor);
        return;
      }

      double rel_x = overlay_state.virtual_display.last_relative_x;
      double rel_y = overlay_state.virtual_display.last_relative_y;
      if (is_point_in_rect(cur_pos, *content_rect)) {
        std::tie(rel_x, rel_y) = point_to_relative(cur_pos, *content_rect);
      }

      const POINT target_pt = relative_to_point(rel_x, rel_y, *game_rect);
      overlay_state.virtual_display.last_relative_x = rel_x;
      overlay_state.virtual_display.last_relative_y = rel_y;
      adjust_virtual_cursor_speed(overlay_state, *game_rect, *content_rect);
      reliable_set_cursor_pos(overlay_state, target_pt, &(*game_rect));
      set_virtual_cursor_state(state, VirtualCursorState::InGameOnVirtual);
      sync_virtual_cursor_redraw(state);
    } else {
      if (overlay_state.virtual_display.cursor_state == VirtualCursorState::InGameOnVirtual) {
        return_cursor_to_viewing_monitor(state);
      } else {
        restore_virtual_cursor_speed(overlay_state);
        restore_game_clip_cursor(overlay_state);
      }
      set_virtual_cursor_state(state, VirtualCursorState::Inactive);
    }
    return;
  }

  if (is_game_or_overlay) {
    if (hwnd == overlay_state.window.target_window && overlay_state.window.overlay_hwnd) {
      PostMessage(overlay_state.window.overlay_hwnd, WM_GAME_WINDOW_FOREGROUND, 0, 0);
    }
  } else {
    restore_taskbar_redraw(state);
  }
}

auto initialize_interaction(core::AppState& state) -> std::expected<void, std::string> {
  g_app_state = &state;

  // 保存目标窗口所属进程 ID。
  // 后面注册“目标窗口销毁”hook 时会把监听范围限制到这个进程，
  // 避免收到无关进程的销毁噪声。
  if (state.overlay->window.target_window) {
    DWORD process_id;
    GetWindowThreadProcessId(state.overlay->window.target_window, &process_id);
    state.overlay->interaction.game_process_id = process_id;
  }

  // 钩子安装时前台窗口可能早已稳定，不会自动补发 EVENT_SYSTEM_FOREGROUND；
  // 启动阶段需要主动读取一次当前前台窗口来初始化焦点状态。
  refresh_focus_state(state);

  return {};
}

auto install_window_event_hook(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  // 这个 hook 监听全局前台切换。
  // overlay 需要知道“现在前台还是不是游戏/overlay”，
  // 这样才能决定是否压制任务栏重绘，以及是否调整窗口层级。
  if (!overlay_state.interaction.foreground_event_hook) {
    overlay_state.interaction.foreground_event_hook =
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, win_event_proc,
                        0, 0, WINEVENT_OUTOFCONTEXT);

    if (!overlay_state.interaction.foreground_event_hook) {
      DWORD error = GetLastError();
      auto error_msg = std::format("Failed to install foreground event hook. Error: {}", error);
      Logger().error(error_msg);
      return std::unexpected(error_msg);
    }
  }

  // 这个 hook 只监听目标进程里的“窗口对象销毁”。
  // 我们真正关心的是目标游戏窗口消失，此时 overlay 应该跟着退出。
  if (!overlay_state.interaction.target_window_event_hook) {
    overlay_state.interaction.target_window_event_hook =
        SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, win_event_proc,
                        overlay_state.interaction.game_process_id, 0,
                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    if (!overlay_state.interaction.target_window_event_hook) {
      if (overlay_state.interaction.foreground_event_hook) {
        UnhookWinEvent(overlay_state.interaction.foreground_event_hook);
        overlay_state.interaction.foreground_event_hook = nullptr;
      }

      DWORD error = GetLastError();
      auto error_msg = std::format("Failed to install target window event hook. Error: {}", error);
      Logger().error(error_msg);
      return std::unexpected(error_msg);
    }
  }

  Logger().info("Window event hooks installed successfully");
  return {};
}

auto uninstall_hooks(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;

  if (overlay_state.interaction.foreground_event_hook) {
    UnhookWinEvent(overlay_state.interaction.foreground_event_hook);
    overlay_state.interaction.foreground_event_hook = nullptr;
  }

  if (overlay_state.interaction.target_window_event_hook) {
    UnhookWinEvent(overlay_state.interaction.target_window_event_hook);
    overlay_state.interaction.target_window_event_hook = nullptr;
  }
}

auto suppress_taskbar_redraw(core::AppState& state) -> void {
  if (state.overlay->interaction.taskbar_redraw_suppressed) {
    return;  // 已经禁止了，无需重复操作
  }

  HWND taskbar = FindWindow(L"Shell_TrayWnd", nullptr);
  if (taskbar) {
    SendMessage(taskbar, WM_SETREDRAW, FALSE, 0);
    state.overlay->interaction.taskbar_redraw_suppressed = true;
    Logger().debug("[Overlay] Taskbar redraw suppressed");
  }
}

auto restore_taskbar_redraw(core::AppState& state) -> void {
  HWND taskbar = FindWindow(L"Shell_TrayWnd", nullptr);
  if (taskbar) {
    SendMessage(taskbar, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(taskbar, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    state.overlay->interaction.taskbar_redraw_suppressed = false;
  }
}

auto update_game_window_position(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;

  if (!overlay_state.window.target_window) return;

  POINT current_pos{};
  if (!GetCursorPos(&current_pos)) {
    return;
  }

  // 计算叠加层窗口的位置
  int overlay_left = overlay_state.window.screen_left +
                     (overlay_state.window.screen_width - overlay_state.window.window_width) / 2;
  int overlay_top = overlay_state.window.screen_top +
                    (overlay_state.window.screen_height - overlay_state.window.window_height) / 2;

  // 只有鼠标位于 overlay 显示区域内时，才根据鼠标位置“拖动”游戏窗口。
  // 这样用户把鼠标移到别处时，不会继续改游戏窗口位置。
  if (current_pos.x >= overlay_left &&
      current_pos.x <= (overlay_left + overlay_state.window.window_width) &&
      current_pos.y >= overlay_top &&
      current_pos.y <= (overlay_top + overlay_state.window.window_height)) {
    // 光标锚点：鼠标下的游戏窗内相对位置保持在光标处（跟手拖动）。
    auto try_move_target = [&](double relative_x, double relative_y) {
      int new_game_x =
          static_cast<int>(-relative_x * overlay_state.window.cached_game_width + current_pos.x);
      int new_game_y =
          static_cast<int>(-relative_y * overlay_state.window.cached_game_height + current_pos.y);

      if (overlay_state.interaction.is_game_focused) {
        suppress_taskbar_redraw(state);
      }

      POINT new_game_pos = {new_game_x, new_game_y};
      if (auto& last_pos = overlay_state.interaction.last_game_window_pos;
          last_pos && last_pos->x == new_game_pos.x && last_pos->y == new_game_pos.y) {
        return;
      }

      if (SetWindowPos(
              overlay_state.window.target_window, nullptr, new_game_x, new_game_y, 0, 0,
              SWP_NOSIZE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_NOSENDCHANGING)) {
        overlay_state.interaction.last_game_window_pos = new_game_pos;
      }
    };

    // 在黑边模式下，计算实际的游戏显示区域
    if (overlay_state.window.use_letterbox_mode) {
      // 使用工具函数计算黑边区域，与渲染部分保持一致
      auto [content_left, content_top, content_width, content_height] =
          geometry::calculate_letterbox_area(
              overlay_state.window.screen_width, overlay_state.window.screen_height,
              overlay_state.window.cached_game_width, overlay_state.window.cached_game_height);
      content_left += overlay_state.window.screen_left;
      content_top += overlay_state.window.screen_top;

      // 检查鼠标是否在游戏显示区域内
      if (current_pos.x >= content_left && current_pos.x < (content_left + content_width) &&
          current_pos.y >= content_top && current_pos.y < (content_top + content_height)) {
        // 计算鼠标在游戏显示区域中的相对位置（0.0 到 1.0）
        double relative_x = (current_pos.x - content_left) / static_cast<double>(content_width);
        double relative_y = (current_pos.y - content_top) / static_cast<double>(content_height);
        try_move_target(relative_x, relative_y);
      }
    } else {
      // 非黑边模式：整个 overlay 都是有效显示区，直接按整个 overlay 计算相对位置。
      double relative_x =
          (current_pos.x - overlay_left) / static_cast<double>(overlay_state.window.window_width);
      double relative_y =
          (current_pos.y - overlay_top) / static_cast<double>(overlay_state.window.window_height);
      try_move_target(relative_x, relative_y);
    }
  }
}

auto return_cursor_to_viewing_monitor(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  restore_virtual_cursor_speed(overlay_state);

  auto content_rect = get_overlay_content_rect(overlay_state);
  if (!content_rect) {
    restore_game_clip_cursor(overlay_state, true);
    return;
  }

  POINT cur_pos{};
  if (!GetCursorPos(&cur_pos)) {
    restore_game_clip_cursor(overlay_state, true);
    return;
  }

  if (auto game_rect = get_target_client_rect_screen(overlay_state.window.target_window);
      game_rect && is_point_in_rect(cur_pos, *game_rect)) {
    auto [rel_x, rel_y] = point_to_relative(cur_pos, *game_rect);
    overlay_state.virtual_display.last_relative_x = rel_x;
    overlay_state.virtual_display.last_relative_y = rel_y;
    const POINT mapped = relative_to_point(rel_x, rel_y, *content_rect);
    reliable_set_cursor_pos(overlay_state, mapped, nullptr);
    return;
  }

  // 目标窗口已销毁但光标仍滞留在虚拟屏时，按上次相对位置把鼠标救回物理展示屏。
  if (is_point_in_rect(cur_pos, overlay_state.virtual_display.monitor_info.monitor_rect)) {
    const POINT mapped =
        relative_to_point(overlay_state.virtual_display.last_relative_x,
                          overlay_state.virtual_display.last_relative_y, *content_rect);
    reliable_set_cursor_pos(overlay_state, mapped, nullptr);
    return;
  }

  restore_game_clip_cursor(overlay_state);
}

auto update_virtual_display_cursor(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (!overlay_state.running.load(std::memory_order_acquire) ||
      overlay_state.mode != OverlayMode::VirtualDisplay ||
      overlay_state.is_transforming.load(std::memory_order_acquire)) {
    return;
  }

  HWND target_window = overlay_state.window.target_window;
  if (!target_window || !IsWindow(target_window)) {
    return;
  }

  auto& vd = overlay_state.virtual_display;
  const HWND fg = GetForegroundWindow();
  if (fg != target_window) {
    if (vd.cursor_state == VirtualCursorState::InGameOnVirtual) {
      return_cursor_to_viewing_monitor(state);
    } else {
      restore_virtual_cursor_speed(overlay_state);
      restore_game_clip_cursor(overlay_state);
    }
    set_virtual_cursor_state(state, VirtualCursorState::Inactive);
    overlay_state.interaction.is_game_focused = false;
    return;
  }

  if (vd.cursor_state == VirtualCursorState::Inactive) {
    update_focus_state(state, target_window);
    return;
  }

  auto game_rect = get_target_client_rect_screen(target_window);
  auto content_rect = get_overlay_content_rect(overlay_state);
  POINT cur_pos{};
  if (!game_rect || !content_rect || !GetCursorPos(&cur_pos)) {
    return;
  }

  if (vd.cursor_state == VirtualCursorState::InGameOnVirtual) {
    // 窗口尺寸或缩放比变化时自动重新校准虚拟屏指针速度与 ClipCursor（无变化时零系统调用）。
    adjust_virtual_cursor_speed(overlay_state, *game_rect, *content_rect);

    const POINT raw_cur_pos = cur_pos;
    const bool inside_game = is_point_in_rect(raw_cur_pos, *game_rect);
    const bool on_virtual_monitor = is_point_in_rect(raw_cur_pos, vd.monitor_info.monitor_rect);

    // 若外部异常将光标带离虚拟屏（非正常跨边），不要误把另一屏坐标当作越过某条边界。
    if (!inside_game && !on_virtual_monitor) {
      restore_virtual_cursor_speed(overlay_state);
      restore_game_clip_cursor(overlay_state);
      set_virtual_cursor_state(state, VirtualCursorState::OnViewingMonitor);
      return;
    }

    // 仅当光标真正在游戏客户区内时更新相对坐标，避免跨出边界时被非同屏坐标污染另一轴。
    if (inside_game) {
      auto [rel_x, rel_y] = point_to_relative(raw_cur_pos, *game_rect);
      vd.last_relative_x = rel_x;
      vd.last_relative_y = rel_y;
    }

    // 游戏隐藏光标（3D 视角锁定/自由漫游）或按住鼠标键期间禁止跨边/浮窗交接，天然防误触。
    const bool can_handoff = !is_any_mouse_button_down() && is_system_cursor_showing() &&
                             !is_center_locked_camera(*game_rect);
    if (can_handoff) {
      const POINT mapped_p =
          relative_to_point(vd.last_relative_x, vd.last_relative_y, *content_rect);

      // 优先检查是否跨过游戏画面边界进入物理屏留白/相邻物理屏（如竖屏右侧去操作悬浮窗）。
      if (auto exit_pt = try_compute_edge_exit_point(overlay_state, raw_cur_pos, *game_rect,
                                                     *content_rect, mapped_p, on_virtual_monitor)) {
        restore_virtual_cursor_speed(overlay_state);
        reliable_set_cursor_pos(overlay_state, *exit_pt, nullptr);
        set_virtual_cursor_state(state, VirtualCursorState::OnViewingMonitor);
        return;
      }

      // 若已达阈值但外侧无物理屏，清空累计推动量避免在贴边移动时每个 WM_INPUT 包都重复触发检测。
      if (vd.edge_push_left >= kEdgeExitRawThreshold ||
          vd.edge_push_right >= kEdgeExitRawThreshold ||
          vd.edge_push_top >= kEdgeExitRawThreshold ||
          vd.edge_push_bottom >= kEdgeExitRawThreshold) {
        reset_edge_push(vd);
      }

      // 浮窗叠在游戏画面内部时，滑入浮窗区域直接无感交接。
      if (auto fw_rect = get_visible_floating_window_rect(state);
          fw_rect && is_point_in_rect(mapped_p, *fw_rect)) {
        restore_virtual_cursor_speed(overlay_state);
        reliable_set_cursor_pos(overlay_state, mapped_p, nullptr);
        set_virtual_cursor_state(state, VirtualCursorState::OnViewingMonitor);
        return;
      }
    } else {
      reset_edge_push(vd);
    }

    apply_game_clip_cursor(overlay_state, *game_rect);
    sync_virtual_cursor_redraw(state);
    return;
  }

  if (vd.cursor_state == VirtualCursorState::OnViewingMonitor) {
    // 拖拽浮窗、点击其他控件或打开右键菜单期间绝不打断。
    if (is_any_mouse_button_down() || is_menu_mode_active()) {
      return;
    }

    auto fw_rect = get_visible_floating_window_rect(state);
    const bool still_on_floating =
        fw_rect && is_point_in_rect(cur_pos, *fw_rect, kFloatingWindowExitHysteresisPx);
    const HWND overlay_hwnd = overlay_state.window.overlay_hwnd;
    const bool overlay_unoccluded = overlay_hwnd && (WindowFromPoint(cur_pos) == overlay_hwnd);
    if (!still_on_floating && is_point_in_rect(cur_pos, *content_rect) && overlay_unoccluded) {
      auto [rel_x, rel_y] = point_to_relative(cur_pos, *content_rect);
      vd.last_relative_x = rel_x;
      vd.last_relative_y = rel_y;
      const POINT mapped_v = relative_to_point(rel_x, rel_y, *game_rect);
      adjust_virtual_cursor_speed(overlay_state, *game_rect, *content_rect);
      reliable_set_cursor_pos(overlay_state, mapped_v, &(*game_rect));
      set_virtual_cursor_state(state, VirtualCursorState::InGameOnVirtual);
      sync_virtual_cursor_redraw(state);
    }
  }
}

auto handle_raw_mouse_input(core::AppState& state, HRAWINPUT raw_input) -> void {
  auto& overlay_state = *state.overlay;
  if (!raw_input || !overlay_state.running.load(std::memory_order_acquire) ||
      overlay_state.mode != OverlayMode::VirtualDisplay ||
      overlay_state.is_transforming.load(std::memory_order_acquire) ||
      overlay_state.virtual_display.cursor_state != VirtualCursorState::InGameOnVirtual) {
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

  auto& vd = overlay_state.virtual_display;
  if (is_any_mouse_button_down() || !is_system_cursor_showing()) {
    reset_edge_push(vd);
    return;
  }

  auto game_rect = get_target_client_rect_screen(overlay_state.window.target_window);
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
    update_virtual_display_cursor(state);
  }
}

auto handle_floating_window_shown(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (!overlay_state.running.load(std::memory_order_acquire) ||
      overlay_state.mode != OverlayMode::VirtualDisplay ||
      overlay_state.is_transforming.load(std::memory_order_acquire) ||
      overlay_state.virtual_display.cursor_state != VirtualCursorState::InGameOnVirtual) {
    return;
  }

  auto fw_rect = get_visible_floating_window_rect(state);
  auto content_rect = get_overlay_content_rect(overlay_state);
  if (!fw_rect || !content_rect) {
    return;
  }

  // 若浮窗位于游戏画面内容区外（如竖屏侧边留白），呼出时直接把真光标交接到浮窗中心。
  RECT intersection{};
  if (!IntersectRect(&intersection, &(*fw_rect), &(*content_rect))) {
    const LONG center_x = (fw_rect->left + fw_rect->right) / 2;
    const LONG center_y = (fw_rect->top + fw_rect->bottom) / 2;
    restore_virtual_cursor_speed(overlay_state);
    reliable_set_cursor_pos(overlay_state, POINT{center_x, center_y}, nullptr);
    set_virtual_cursor_state(state, VirtualCursorState::OnViewingMonitor);
  }
}

auto handle_window_event(core::AppState& state, DWORD event, HWND hwnd) -> void {
  if (event == EVENT_SYSTEM_FOREGROUND) {
    update_focus_state(state, hwnd);
  }
}

auto refresh_focus_state(core::AppState& state) -> void {
  // 虚拟屏模式下把焦点同步路由到 window_manager_thread，保证 cursor_state 单线程读写。
  if (state.overlay->mode == OverlayMode::VirtualDisplay && state.overlay->window.timer_window &&
      IsWindow(state.overlay->window.timer_window)) {
    PostMessageW(state.overlay->window.timer_window, WM_WINDOW_EVENT,
                 static_cast<WPARAM>(EVENT_SYSTEM_FOREGROUND),
                 reinterpret_cast<LPARAM>(GetForegroundWindow()));
    return;
  }

  // 使用系统当前前台窗口做一次同步，供 direct-start 或其它无前台切换的路径复用。
  update_focus_state(state, GetForegroundWindow());
}

auto cleanup_interaction(core::AppState& state) -> void {
  uninstall_hooks(state);
  restore_virtual_cursor_speed(*state.overlay);
  restore_game_clip_cursor(*state.overlay);
  state.overlay->interaction.last_game_window_pos.reset();
  if (state.overlay->interaction.taskbar_redraw_suppressed) {
    restore_taskbar_redraw(state);  // 确保任务栏重绘被恢复
  }
  g_app_state = nullptr;
}

auto handle_overlay_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                            LPARAM lParam) -> std::pair<bool, LRESULT> {
  auto& overlay_state = *state.overlay;

  // overlay 的“控制面板”。
  // 外部线程和系统回调尽量只投递消息，真正修改 overlay 状态统一在这里做。
  switch (message) {
    case WM_GAME_WINDOW_FOREGROUND: {
      // 处理游戏窗口前台事件
      if (overlay_state.window.target_window) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        if (overlay_state.mode == OverlayMode::MoveWindow) {
          SetWindowPos(overlay_state.window.target_window, hwnd, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS |
                           SWP_ASYNCWINDOWPOS);
        }
      }
      return {true, 1};
    }

    case WM_MOUSEACTIVATE: {
      if (overlay_state.mode == OverlayMode::VirtualDisplay) {
        return {true, MA_NOACTIVATE};
      }
      break;
    }

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
      if (overlay_state.mode == OverlayMode::VirtualDisplay &&
          !overlay_state.is_transforming.load(std::memory_order_acquire)) {
        HWND target = overlay_state.window.target_window;
        auto content_rect = get_overlay_content_rect(overlay_state);
        POINT cur_pos{};
        if (target && IsWindow(target) && content_rect && GetCursorPos(&cur_pos) &&
            is_point_in_rect(cur_pos, *content_rect)) {
          // 仅激活游戏窗口，由 window_manager_thread 的 update_focus_state 基于当前点击位置
          // 统一执行 reliable_set_cursor_pos，避免跨线程重复移光标与输入队列弹回。
          SetForegroundWindow(target);
        }
        return {true, 0};
      }
      break;
    }

    case WM_SCHEDULE_OVERLAY_CLEANUP: {
      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      if (SetTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID, 3000, nullptr) == 0) {
        Logger().error("Failed to schedule delayed overlay cleanup");
        return {true, 0};
      }

      return {true, 1};
    }

    case WM_CANCEL_OVERLAY_CLEANUP: {
      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      return {true, 1};
    }

    case WM_IMMEDIATE_OVERLAY_CLEANUP: {
      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      features::overlay::capture::cleanup_capture(state);
      features::overlay::rendering::cleanup_rendering(state);
      Logger().info("Overlay cleaned up");
      return {true, 1};
    }

    case WM_TARGET_WINDOW_DESTROYED: {
      Logger().info("Target window destroyed, stopping overlay");

      // 目标窗口已不存在，所以这里走“不恢复目标窗口”的 stop 变体。
      features::overlay::stop_overlay(state, false);

      return {true, 1};
    }

    case WM_APPLY_CAPTURE_SIZE: {
      const int capture_width = static_cast<int>(wParam);
      const int capture_height = static_cast<int>(lParam);
      auto& window = overlay_state.window;

      if (!geometry::should_use_overlay(capture_width, capture_height, window.screen_width,
                                        window.screen_height)) {
        features::overlay::stop_overlay(state);
        return {true, 0};
      }

      if (auto recreate_result = utils::graphics::capture::recreate_frame_pool(
              state.overlay->capture_state.session, capture_width, capture_height);
          !recreate_result) {
        Logger().error("{}", recreate_result.error());
        features::overlay::stop_overlay(state);
        return {true, 0};
      }

      state.overlay->capture_state.last_frame_width.store(capture_width, std::memory_order_release);
      state.overlay->capture_state.last_frame_height.store(capture_height,
                                                           std::memory_order_release);
      state.overlay->rendering.create_new_srv = true;

      window::set_overlay_window_size(state, capture_width, capture_height);

      return {true, 0};
    }

    case WM_SIZE: {
      // 处理窗口大小变化
      if (!overlay_state.rendering.d3d_initialized) {
        return {true, 0};
      }

      // 更新窗口尺寸
      overlay_state.window.window_width = LOWORD(lParam);
      overlay_state.window.window_height = HIWORD(lParam);

      // 调整渲染系统大小
      if (auto result = rendering::resize_rendering(state); !result) {
        Logger().error("Failed to resize overlay rendering: {}", result.error());
      }

      return {true, 0};
    }

    case WM_TIMER: {
      if (wParam != OVERLAY_CLEANUP_TIMER_ID) {
        break;
      }

      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      features::overlay::capture::cleanup_capture(state);
      features::overlay::rendering::cleanup_rendering(state);
      Logger().info("Overlay cleaned up");
      return {true, 1};
    }

    case WM_DESTROY:
      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      return {true, 0};
  }

  return {false, 0};
}

}  // namespace features::overlay::interaction
