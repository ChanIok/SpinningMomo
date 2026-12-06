#include "features/overlay/modes/move_window.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::modes::move_window {

namespace {

constexpr UINT kTaskbarMessageTimeoutMs = 100;

auto suppress_taskbar_redraw(core::AppState& state) -> void {
  auto& mw = state.overlay->session.move_window;
  if (mw.taskbar_redraw_suppressed) {
    return;
  }

  HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (!taskbar) {
    return;
  }

  // 使用带超时的 SendMessageTimeoutW，避免 Explorer 短暂卡顿时阻塞 worker 线程。
  DWORD_PTR result = 0;
  if (SendMessageTimeoutW(taskbar, WM_SETREDRAW, FALSE, 0, SMTO_ABORTIFHUNG,
                          kTaskbarMessageTimeoutMs, &result) != 0) {
    mw.taskbar_redraw_suppressed = true;
    Logger().debug("[Overlay] Taskbar redraw suppressed");
  }
}

auto restore_taskbar_redraw(core::AppState& state) -> void {
  auto& mw = state.overlay->session.move_window;
  HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (taskbar) {
    DWORD_PTR result = 0;
    SendMessageTimeoutW(taskbar, WM_SETREDRAW, TRUE, 0, SMTO_ABORTIFHUNG, kTaskbarMessageTimeoutMs,
                        &result);
    RedrawWindow(taskbar, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
  }
  mw.taskbar_redraw_suppressed = false;
}

}  // namespace

auto on_first_frame_shown(core::AppState& state) -> std::expected<void, std::string> {
  HWND target = state.overlay->session.target_window;
  if (!target || !IsWindow(target)) {
    return std::unexpected("Invalid target window");
  }

  LONG ex_style = GetWindowLongW(target, GWL_EXSTYLE);
  SetWindowLongW(target, GWL_EXSTYLE, ex_style | WS_EX_LAYERED);

  // alpha=1 在视觉上几乎完全透明，同时仍可接收穿透 overlay_hwnd 的鼠标点击。
  if (!SetLayeredWindowAttributes(target, 0, 1, LWA_ALPHA)) {
    DWORD error = GetLastError();
    return std::unexpected(
        std::format("Failed to set layered window attributes. Error: {}", error));
  }

  Logger().debug("Set target window layered for MoveWindow overlay");
  return {};
}

auto place_target_behind_overlay(HWND target_window, HWND overlay_hwnd) -> void {
  if (!target_window || !overlay_hwnd) {
    return;
  }

  SetWindowPos(target_window, overlay_hwnd, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS |
                   SWP_ASYNCWINDOWPOS);
}

auto on_timer_tick(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  HWND target = session.target_window;
  if (!target) {
    return;
  }

  POINT current_pos{};
  if (!GetCursorPos(&current_pos)) {
    return;
  }

  auto content_rect =
      geometry::get_overlay_content_rect(session.layout, overlay_state.use_letterbox_mode);
  if (!content_rect || !geometry::is_point_in_rect(current_pos, *content_rect)) {
    return;
  }

  const LONG content_w = content_rect->right - content_rect->left;
  const LONG content_h = content_rect->bottom - content_rect->top;
  if (content_w <= 0 || content_h <= 0) {
    return;
  }

  // 光标锚点：让鼠标下的游戏客户区相对位置对齐到当前光标位置（跟手拖动）。
  const double relative_x = (current_pos.x - content_rect->left) / static_cast<double>(content_w);
  const double relative_y = (current_pos.y - content_rect->top) / static_cast<double>(content_h);

  const int new_game_x =
      static_cast<int>(-relative_x * session.layout.cached_game_width + current_pos.x);
  const int new_game_y =
      static_cast<int>(-relative_y * session.layout.cached_game_height + current_pos.y);

  if (session.worker.is_game_focused) {
    suppress_taskbar_redraw(state);
  }

  POINT new_game_pos{new_game_x, new_game_y};
  if (auto& last_pos = session.move_window.last_game_window_pos;
      last_pos && last_pos->x == new_game_pos.x && last_pos->y == new_game_pos.y) {
    return;
  }

  if (SetWindowPos(
          target, nullptr, new_game_x, new_game_y, 0, 0,
          SWP_NOSIZE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_NOSENDCHANGING)) {
    session.move_window.last_game_window_pos = new_game_pos;
  }
}

auto on_foreground_changed(core::AppState& state, HWND fg_hwnd) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  const bool is_game_or_overlay =
      (fg_hwnd == session.target_window || fg_hwnd == overlay_state.host.overlay_hwnd);
  session.worker.is_game_focused = is_game_or_overlay;

  if (is_game_or_overlay) {
    if (fg_hwnd == session.target_window && overlay_state.host.overlay_hwnd) {
      PostMessageW(overlay_state.host.overlay_hwnd, WM_GAME_WINDOW_FOREGROUND, 0, 0);
    }
    if (session.layout.overlay_window_shown) {
      suppress_taskbar_redraw(state);
    }
  } else if (session.move_window.taskbar_redraw_suppressed) {
    restore_taskbar_redraw(state);
  }
}

auto on_transform_finished(core::AppState& state) -> void { suppress_taskbar_redraw(state); }

auto restore_target_window_style(core::AppState& state) -> void {
  HWND target = state.overlay->session.target_window;
  if (!target || !IsWindow(target)) {
    return;
  }

  LONG ex_style = GetWindowLongW(target, GWL_EXSTYLE);
  if ((ex_style & WS_EX_LAYERED) != 0) {
    SetWindowLongW(target, GWL_EXSTYLE, ex_style & ~WS_EX_LAYERED);
    RedrawWindow(target, nullptr, nullptr,
                 RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
  }
}

auto restore_game_window(core::AppState& state) -> void {
  auto& session = state.overlay->session;
  HWND target = session.target_window;
  if (!target || !IsWindow(target)) {
    return;
  }

  restore_target_window_style(state);

  auto dimensions = geometry::get_window_dimensions(target);
  if (!dimensions) {
    return;
  }

  auto [width, height] = *dimensions;
  if (width <= 0 || height <= 0) {
    return;
  }

  const auto& layout = session.layout;
  const int left = layout.screen_left + (layout.screen_width - width) / 2;
  const int top = layout.screen_top + (layout.screen_height - height) / 2;

  SetWindowPos(target, HWND_TOP, left, top, 0, 0,
               SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE);
  SetForegroundWindow(target);
}

auto cleanup(core::AppState& state) -> void {
  auto& mw = state.overlay->session.move_window;
  mw.last_game_window_pos.reset();
  if (mw.taskbar_redraw_suppressed) {
    restore_taskbar_redraw(state);
  }
}

}  // namespace features::overlay::modes::move_window
