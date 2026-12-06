#include "features/preview/interaction.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/windowsx.hpp"

#include "core/state/app_state.hpp"
#include "features/preview/state.hpp"
#include "features/preview/types.hpp"
#include "features/preview/viewport.hpp"
#include "utils/display/display_geometry.hpp"
#include "utils/logger/logger.hpp"
#include "utils/throttle/throttle.hpp"

namespace features::preview::interaction {

namespace {

constexpr UINT kTaskbarMessageTimeoutMs = 100;

auto suppress_taskbar_redraw(core::AppState& state) -> void {
  if (state.preview->interaction.taskbar_redraw_suppressed) {
    return;
  }

  HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (taskbar) {
    // 对外部进程窗口发消息必须带超时，防止 Explorer 无响应时卡死主 UI 线程。
    DWORD_PTR ignored = 0;
    if (SendMessageTimeoutW(taskbar, WM_SETREDRAW, FALSE, 0, SMTO_ABORTIFHUNG,
                            kTaskbarMessageTimeoutMs, &ignored) != 0) {
      state.preview->interaction.taskbar_redraw_suppressed = true;
      Logger().debug("Taskbar redraw suppressed");
    }
  }
}

auto restore_taskbar_redraw(core::AppState& state) -> void {
  if (!state.preview->interaction.taskbar_redraw_suppressed) {
    return;
  }

  state.preview->interaction.taskbar_redraw_suppressed = false;

  HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
  if (taskbar) {
    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(taskbar, WM_SETREDRAW, TRUE, 0, SMTO_ABORTIFHUNG, kTaskbarMessageTimeoutMs,
                        &ignored);
    RedrawWindow(taskbar, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    Logger().debug("Taskbar redraw restored");
  }
}

auto is_point_in_drag_bar(const core::AppState& state, POINT pt) -> bool {
  return pt.y < state.preview->dpi_sizes.drag_bar_height;
}

auto get_border_hit_test(const core::AppState& state, HWND hwnd, POINT pt) -> LRESULT {
  RECT rc{};
  GetClientRect(hwnd, &rc);

  const int border_width = state.preview->dpi_sizes.border_width;

  if (pt.x <= border_width) {
    if (pt.y <= border_width) return HTTOPLEFT;
    if (pt.y >= rc.bottom - border_width) return HTBOTTOMLEFT;
    return HTLEFT;
  }
  if (pt.x >= rc.right - border_width) {
    if (pt.y <= border_width) return HTTOPRIGHT;
    if (pt.y >= rc.bottom - border_width) return HTBOTTOMRIGHT;
    return HTRIGHT;
  }
  if (pt.y <= border_width) return HTTOP;
  if (pt.y >= rc.bottom - border_width) return HTBOTTOM;

  return HTCLIENT;
}

auto move_game_window_to_position(core::AppState& state, float relative_x, float relative_y)
    -> void {
  HWND target_window = state.preview->target_window;
  if (!target_window) {
    return;
  }

  auto move_context = viewport::get_move_context(state);
  if (!move_context) {
    Logger().error("Preview screen rect is not initialized");
    return;
  }

  const int game_width = move_context->game_window_rect.right - move_context->game_window_rect.left;
  const int game_height =
      move_context->game_window_rect.bottom - move_context->game_window_rect.top;

  const POINT new_pos = utils::display_geometry::calculate_window_position_for_viewport(
      move_context->screen_rect, game_width, game_height, relative_x, relative_y);

  if (auto& last_pos = state.preview->interaction.last_game_window_pos;
      last_pos && last_pos->x == new_pos.x && last_pos->y == new_pos.y) {
    return;
  }

  state.preview->interaction.last_game_window_pos = new_pos;
  SetWindowPos(target_window, nullptr, new_pos.x, new_pos.y, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_NOSENDCHANGING);
}

auto start_window_drag(core::AppState& state, HWND hwnd, POINT pt) -> void {
  state.preview->interaction.is_dragging = true;
  state.preview->interaction.drag_start = pt;
  SetCapture(hwnd);
}

auto update_window_drag(core::AppState& state, HWND hwnd, POINT pt) -> void {
  if (!state.preview->interaction.is_dragging) {
    return;
  }

  RECT rect{};
  GetWindowRect(hwnd, &rect);
  const int delta_x = pt.x - state.preview->interaction.drag_start.x;
  const int delta_y = pt.y - state.preview->interaction.drag_start.y;

  SetWindowPos(hwnd, nullptr, rect.left + delta_x, rect.top + delta_y, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER);
}

auto end_window_drag(core::AppState& state, HWND hwnd) -> void {
  state.preview->interaction.is_dragging = false;
  if (GetCapture() == hwnd) {
    ReleaseCapture();
  }
}

auto start_viewport_drag(core::AppState& state, HWND hwnd) -> bool {
  // 游戏需要保持激活，后台预览窗可能收不到窗外的松开消息，因此只在拖拽期间检查按键。
  if (SetTimer(hwnd, TIMER_ID_VIEWPORT_DRAG, 30, nullptr) == 0) {
    Logger().error("Failed to start preview drag button tracking");
    return false;
  }

  auto& interaction = state.preview->interaction;
  interaction.viewport_dragging = true;
  interaction.last_game_window_pos.reset();

  if (!interaction.move_throttle) {
    interaction.move_throttle =
        utils::throttle::create<float, float>(std::chrono::milliseconds(16));
  } else {
    utils::throttle::reset(*interaction.move_throttle);
  }

  KillTimer(hwnd, TIMER_ID_TASKBAR_REDRAW);
  suppress_taskbar_redraw(state);
  SetCapture(hwnd);
  return true;
}

auto update_viewport_drag(core::AppState& state, HWND hwnd, POINT pt) -> void {
  if (!state.preview->interaction.viewport_dragging) {
    return;
  }

  RECT client_rect{};
  GetClientRect(hwnd, &client_rect);
  const float preview_width = static_cast<float>(client_rect.right - client_rect.left);
  const float preview_height = static_cast<float>(client_rect.bottom - client_rect.top);
  if (preview_width <= 0.0f || preview_height <= 0.0f) {
    return;
  }

  const float relative_x = static_cast<float>(pt.x) / preview_width;
  const float relative_y = static_cast<float>(pt.y) / preview_height;

  utils::throttle::call(
      *state.preview->interaction.move_throttle,
      [&state](float x, float y) { move_game_window_to_position(state, x, y); }, relative_x,
      relative_y);
}

auto end_viewport_drag(core::AppState& state, HWND hwnd) -> void {
  auto& interaction = state.preview->interaction;
  interaction.viewport_dragging = false;
  KillTimer(hwnd, TIMER_ID_VIEWPORT_DRAG);

  if (interaction.move_throttle) {
    utils::throttle::flush(*interaction.move_throttle, [&state](float x, float y) {
      move_game_window_to_position(state, x, y);
    });
  }

  if (GetCapture() == hwnd) {
    ReleaseCapture();
  }

  if (interaction.taskbar_redraw_suppressed) {
    if (SetTimer(hwnd, TIMER_ID_TASKBAR_REDRAW, TASKBAR_REDRAW_DELAY_MS, nullptr) == 0) {
      restore_taskbar_redraw(state);
    }
  }
}

auto handle_mouse_move(core::AppState& state, HWND hwnd, WPARAM wParam, LPARAM lParam) -> LRESULT {
  if (state.preview->interaction.viewport_dragging && (wParam & MK_LBUTTON) == 0) {
    end_viewport_drag(state, hwnd);
    return 0;
  }
  if (state.preview->interaction.is_dragging) {
    update_window_drag(state, hwnd, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
  } else if (state.preview->interaction.viewport_dragging) {
    update_viewport_drag(state, hwnd, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
  }
  return 0;
}

auto handle_left_button_down(core::AppState& state, HWND hwnd, LPARAM lParam) -> LRESULT {
  const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};

  // 顶部隐形拖拽热区或游戏窗口完全可见时，拖拽整个预览窗口
  if (is_point_in_drag_bar(state, pt) || viewport::is_game_window_fully_visible(state)) {
    start_window_drag(state, hwnd, pt);
    return 0;
  }

  if (!start_viewport_drag(state, hwnd)) {
    return 0;
  }

  // 点击在视口框外时立即将游戏窗口移动到点击位置
  if (!viewport::is_point_in_viewport(state, pt)) {
    RECT client_rect{};
    GetClientRect(hwnd, &client_rect);
    const float preview_width = static_cast<float>(client_rect.right - client_rect.left);
    const float preview_height = static_cast<float>(client_rect.bottom - client_rect.top);
    if (preview_width > 0.0f && preview_height > 0.0f) {
      move_game_window_to_position(state, static_cast<float>(pt.x) / preview_width,
                                   static_cast<float>(pt.y) / preview_height);
    }
  }

  return 0;
}

auto handle_left_button_up(core::AppState& state, HWND hwnd) -> LRESULT {
  if (state.preview->interaction.is_dragging) {
    end_window_drag(state, hwnd);
  } else if (state.preview->interaction.viewport_dragging) {
    end_viewport_drag(state, hwnd);
  }
  return 0;
}

auto handle_window_scaling(core::AppState& state, HWND hwnd, int wheel_delta, POINT mouse_pos)
    -> void {
  auto& size = state.preview->size;
  const int old_ideal_size = size.ideal_size;
  int new_ideal_size = static_cast<int>(old_ideal_size * (1.0f + (wheel_delta > 0 ? 0.1f : -0.1f)));
  new_ideal_size = std::clamp(new_ideal_size, size.min_ideal_size, size.max_ideal_size);
  if (new_ideal_size == old_ideal_size) {
    return;
  }

  RECT client_rect{};
  GetClientRect(hwnd, &client_rect);
  const int client_width = client_rect.right - client_rect.left;
  const int client_height = client_rect.bottom - client_rect.top;
  if (client_width <= 0 || client_height <= 0) {
    return;
  }

  size.ideal_size = new_ideal_size;

  int new_width = 0;
  int new_height = 0;
  if (size.aspect_ratio >= 1.0f) {
    new_height = new_ideal_size;
    new_width = static_cast<int>(new_height / size.aspect_ratio);
  } else {
    new_width = new_ideal_size;
    new_height = static_cast<int>(new_width * size.aspect_ratio);
  }

  RECT window_rect{};
  GetWindowRect(hwnd, &window_rect);

  // 以鼠标指向的点为锚点缩放窗口
  const float relative_x = static_cast<float>(mouse_pos.x) / static_cast<float>(client_width);
  const float relative_y = static_cast<float>(mouse_pos.y) / static_cast<float>(client_height);
  const int delta_width = new_width - (window_rect.right - window_rect.left);
  const int delta_height = new_height - (window_rect.bottom - window_rect.top);
  const int new_x = window_rect.left - static_cast<int>(delta_width * relative_x);
  const int new_y = window_rect.top - static_cast<int>(delta_height * relative_y);

  SetWindowPos(hwnd, nullptr, new_x, new_y, new_width, new_height, SWP_NOZORDER | SWP_NOACTIVATE);
}

auto handle_mouse_wheel(core::AppState& state, HWND hwnd, WPARAM wParam, LPARAM lParam) -> LRESULT {
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ScreenToClient(hwnd, &pt);

  if (is_point_in_drag_bar(state, pt)) {
    return 0;
  }

  handle_window_scaling(state, hwnd, GET_WHEEL_DELTA_WPARAM(wParam), pt);
  return 0;
}

auto handle_sizing(core::AppState& state, WPARAM wParam, LPARAM lParam) -> LRESULT {
  auto* rect = reinterpret_cast<RECT*>(lParam);
  int width = rect->right - rect->left;
  int height = rect->bottom - rect->top;
  const auto& size = state.preview->size;

  switch (wParam) {
    case WMSZ_LEFT:
    case WMSZ_RIGHT:
      width = std::max(width, size.min_ideal_size);
      height = static_cast<int>(width * size.aspect_ratio);
      if (wParam == WMSZ_LEFT) {
        rect->left = rect->right - width;
      } else {
        rect->right = rect->left + width;
      }
      rect->bottom = rect->top + height;
      break;

    case WMSZ_TOP:
    case WMSZ_BOTTOM:
      height = std::max(height, size.min_ideal_size);
      width = static_cast<int>(height / size.aspect_ratio);
      if (wParam == WMSZ_TOP) {
        rect->top = rect->bottom - height;
      } else {
        rect->bottom = rect->top + height;
      }
      rect->right = rect->left + width;
      break;

    case WMSZ_TOPLEFT:
    case WMSZ_TOPRIGHT:
    case WMSZ_BOTTOMLEFT:
    case WMSZ_BOTTOMRIGHT:
      width = std::max(width, size.min_ideal_size);
      height = static_cast<int>(width * size.aspect_ratio);
      if (wParam == WMSZ_TOPLEFT || wParam == WMSZ_BOTTOMLEFT) {
        rect->left = rect->right - width;
      } else {
        rect->right = rect->left + width;
      }
      if (wParam == WMSZ_TOPLEFT || wParam == WMSZ_TOPRIGHT) {
        rect->top = rect->bottom - height;
      } else {
        rect->bottom = rect->top + height;
      }
      break;
  }

  state.preview->size.ideal_size = std::max(width, height);
  return TRUE;
}

auto handle_nc_hit_test(core::AppState& state, HWND hwnd, LPARAM lParam) -> LRESULT {
  POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  ScreenToClient(hwnd, &pt);

  // 顶部 24dp 隐形拖拽热区
  if (is_point_in_drag_bar(state, pt)) {
    return HTCAPTION;
  }

  return get_border_hit_test(state, hwnd, pt);
}

auto handle_interaction_timer(core::AppState& state, HWND hwnd, WPARAM wParam)
    -> std::pair<bool, LRESULT> {
  if (wParam == TIMER_ID_VIEWPORT_DRAG) {
    if (!state.preview->interaction.viewport_dragging) {
      KillTimer(hwnd, TIMER_ID_VIEWPORT_DRAG);
      return {true, 0};
    }

    // GetAsyncKeyState 查询物理按键，需要遵循系统的左右键交换设置。
    const int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    if ((GetAsyncKeyState(button) & 0x8000) == 0) {
      end_viewport_drag(state, hwnd);
    }
    return {true, 0};
  }

  if (wParam == TIMER_ID_TASKBAR_REDRAW) {
    KillTimer(hwnd, TIMER_ID_TASKBAR_REDRAW);
    restore_taskbar_redraw(state);
    return {true, 0};
  }

  return {false, 0};
}

}  // namespace

auto cancel_interaction(core::AppState& state) -> void {
  auto& preview = *state.preview;
  preview.interaction.is_dragging = false;
  preview.interaction.viewport_dragging = false;
  preview.interaction.last_game_window_pos.reset();
  if (preview.hwnd) {
    KillTimer(preview.hwnd, TIMER_ID_VIEWPORT_DRAG);
    KillTimer(preview.hwnd, TIMER_ID_TASKBAR_REDRAW);
  }
  if (preview.interaction.move_throttle) {
    utils::throttle::reset(*preview.interaction.move_throttle);
  }
  if (preview.hwnd && GetCapture() == preview.hwnd) {
    ReleaseCapture();
  }
  restore_taskbar_redraw(state);
}

auto handle_interaction_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                                LPARAM lParam) -> std::pair<bool, LRESULT> {
  switch (message) {
    case WM_MOUSEMOVE:
      return {true, handle_mouse_move(state, hwnd, wParam, lParam)};

    case WM_LBUTTONDOWN:
      return {true, handle_left_button_down(state, hwnd, lParam)};

    case WM_LBUTTONUP:
      return {true, handle_left_button_up(state, hwnd)};

    case WM_MOUSEWHEEL:
      return {true, handle_mouse_wheel(state, hwnd, wParam, lParam)};

    case WM_SIZING:
      return {true, handle_sizing(state, wParam, lParam)};

    case WM_NCHITTEST:
      return {true, handle_nc_hit_test(state, hwnd, lParam)};

    case WM_TIMER:
      return handle_interaction_timer(state, hwnd, wParam);

    default:
      return {false, 0};
  }
}

}  // namespace features::preview::interaction
