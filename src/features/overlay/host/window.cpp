#include "features/overlay/host/window.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/host/capture.hpp"
#include "features/overlay/host/renderer.hpp"
#include "features/overlay/modes/move_window.hpp"
#include "features/overlay/modes/virtual_display/cursor_router.hpp"
#include "features/overlay/overlay.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "features/overlay/worker.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::host::window {

namespace {

constexpr wchar_t kOverlayWindowClassName[] = L"OverlayWindowClass";

auto handle_control_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                            LPARAM lParam) -> std::pair<bool, LRESULT> {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;

  switch (message) {
    case WM_GAME_WINDOW_FOREGROUND: {
      if (session.target_window) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        if (session.mode == OverlayMode::MoveWindow) {
          modes::move_window::place_target_behind_overlay(session.target_window, hwnd);
        }
      }
      return {true, 1};
    }

    case WM_MOUSEACTIVATE: {
      if (session.mode == OverlayMode::VirtualDisplay) {
        return {true, MA_NOACTIVATE};
      }
      return {false, 0};
    }

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
      if (session.mode == OverlayMode::VirtualDisplay) {
        modes::virtual_display::cursor_router::on_overlay_click(state);
        return {true, 0};
      }
      return {false, 0};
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
      capture::cleanup_capture(state);
      renderer::cleanup_rendering(state);
      Logger().info("Overlay cleaned up");
      return {true, 1};
    }

    case WM_TARGET_WINDOW_DESTROYED: {
      if (!session.running.load(std::memory_order_acquire)) {
        return {true, 1};
      }
      Logger().info("Target window destroyed, stopping overlay");
      // 目标窗口已不存在，不执行目标窗口恢复逻辑。
      features::overlay::stop_overlay(state, false);
      return {true, 1};
    }

    case WM_APPLY_CAPTURE_SIZE: {
      if (!session.running.load(std::memory_order_acquire)) {
        return {true, 0};
      }

      const int capture_width = static_cast<int>(wParam);
      const int capture_height = static_cast<int>(lParam);

      if (!geometry::should_use_overlay(capture_width, capture_height, session.layout.screen_width,
                                        session.layout.screen_height)) {
        features::overlay::stop_overlay(state);
        return {true, 0};
      }

      if (auto recreate_result = utils::graphics::capture::recreate_frame_pool(
              overlay_state.host.capture_session, capture_width, capture_height);
          !recreate_result) {
        Logger().error("{}", recreate_result.error());
        features::overlay::stop_overlay(state);
        return {true, 0};
      }

      session.last_frame_width.store(capture_width, std::memory_order_release);
      session.last_frame_height.store(capture_height, std::memory_order_release);
      overlay_state.host.create_new_srv = true;

      apply_window_layout(state, capture_width, capture_height);
      return {true, 0};
    }

    case WM_REFRESH_LAYOUT: {
      if (!session.running.load(std::memory_order_acquire)) {
        return {true, 0};
      }

      const int game_width = session.layout.cached_game_width;
      const int game_height = session.layout.cached_game_height;
      if (game_width <= 0 || game_height <= 0) {
        return {true, 0};
      }

      // 原地更新窗口布局与帧池，无需停机/迁回游戏窗口即可无缝切换黑边模式。
      apply_window_layout(state, game_width, game_height);

      if (session.mode == OverlayMode::MoveWindow) {
        session.move_window.last_game_window_pos.reset();
      }

      if (auto recreate_result = utils::graphics::capture::recreate_frame_pool(
              overlay_state.host.capture_session, game_width, game_height);
          !recreate_result) {
        Logger().warn("Failed to refresh overlay frame pool after layout change: {}",
                      recreate_result.error());
      } else {
        overlay_state.host.create_new_srv = true;
      }
      return {true, 1};
    }

    case WM_SIZE: {
      if (!overlay_state.host.d3d_initialized) {
        return {true, 0};
      }

      session.layout.window_width = LOWORD(lParam);
      session.layout.window_height = HIWORD(lParam);

      if (auto result = renderer::resize_rendering(state); !result) {
        Logger().error("Failed to resize overlay rendering: {}", result.error());
      }
      return {true, 0};
    }

    case WM_TIMER: {
      if (wParam != OVERLAY_CLEANUP_TIMER_ID) {
        return {false, 0};
      }

      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      capture::cleanup_capture(state);
      renderer::cleanup_rendering(state);
      Logger().info("Overlay cleaned up");
      return {true, 1};
    }

    case WM_DESTROY: {
      KillTimer(hwnd, OVERLAY_CLEANUP_TIMER_ID);
      return {true, 0};
    }
  }

  return {false, 0};
}

LRESULT CALLBACK overlay_window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  core::AppState* state = nullptr;

  if (message == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    state = reinterpret_cast<core::AppState*>(cs->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  } else {
    state = reinterpret_cast<core::AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }

  if (!state) {
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }

  auto [handled, result] = handle_control_message(*state, hwnd, message, wParam, lParam);
  if (handled) {
    return result;
  }

  return DefWindowProcW(hwnd, message, wParam, lParam);
}

auto register_overlay_window_class(HINSTANCE instance) -> std::expected<void, std::string> {
  WNDCLASSEXW existing{};
  if (GetClassInfoExW(instance, kOverlayWindowClassName, &existing)) {
    return {};
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(WNDCLASSEXW);
  wc.lpfnWndProc = overlay_window_proc;
  wc.hInstance = instance;
  wc.lpszClassName = kOverlayWindowClassName;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);

  if (!RegisterClassExW(&wc)) {
    DWORD error = GetLastError();
    return std::unexpected(
        std::format("Failed to register overlay window class. Error: {}", error));
  }
  return {};
}

}  // namespace

auto ensure_overlay_window(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  if (overlay_state.host.overlay_hwnd && IsWindow(overlay_state.host.overlay_hwnd)) {
    return {};
  }

  const auto& layout = overlay_state.session.layout;
  if (layout.screen_width <= 0 || layout.screen_height <= 0) {
    return std::unexpected{"Overlay screen metrics are not initialized."};
  }

  HINSTANCE instance = GetModuleHandleW(nullptr);
  if (auto result = register_overlay_window_class(instance); !result) {
    return std::unexpected(result.error());
  }

  HWND hwnd = CreateWindowExW(WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                                  WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP,
                              kOverlayWindowClassName, L"Overlay Window", WS_POPUP,
                              layout.screen_left, layout.screen_top, layout.screen_width,
                              layout.screen_height, nullptr, nullptr, instance, &state);
  if (!hwnd) {
    DWORD error = GetLastError();
    auto error_msg = std::format("Failed to create overlay window. Error: {}", error);
    Logger().error(error_msg);
    UnregisterClassW(kOverlayWindowClassName, instance);
    return std::unexpected(error_msg);
  }

  overlay_state.host.overlay_hwnd = hwnd;
  Logger().info("Overlay window created successfully");
  return {};
}

auto configure_overlay_window_mode(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  HWND hwnd = overlay_state.host.overlay_hwnd;
  if (!hwnd || !IsWindow(hwnd)) {
    return;
  }

  const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  LONG_PTR new_ex_style = ex_style;
  if (overlay_state.session.mode == OverlayMode::VirtualDisplay) {
    // 虚拟屏模式下允许 overlay 接收点击，用于在游戏失焦时点击画面唤回游戏。
    new_ex_style &= ~WS_EX_TRANSPARENT;
  } else {
    new_ex_style |= WS_EX_TRANSPARENT;
  }

  if (new_ex_style == ex_style) {
    return;
  }

  SetWindowLongPtrW(hwnd, GWL_EXSTYLE, new_ex_style);
  SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

auto apply_window_layout(core::AppState& state, int game_width, int game_height) -> void {
  auto& overlay_state = *state.overlay;
  auto& layout = overlay_state.session.layout;
  if (layout.screen_width <= 0 || layout.screen_height <= 0) {
    Logger().error("Overlay screen metrics are not initialized");
    return;
  }

  layout.cached_game_width = game_width;
  layout.cached_game_height = game_height;

  int left = layout.screen_left;
  int top = layout.screen_top;
  int width = layout.screen_width;
  int height = layout.screen_height;

  if (overlay_state.use_letterbox_mode) {
    layout.window_width = layout.screen_width;
    layout.window_height = layout.screen_height;
    Logger().debug("Using letterbox mode, using full screen size: {}x{}", width, height);
  } else {
    auto [window_width, window_height] = geometry::calculate_overlay_dimensions(
        game_width, game_height, layout.screen_width, layout.screen_height);
    layout.window_width = window_width;
    layout.window_height = window_height;
    width = window_width;
    height = window_height;
    left += (layout.screen_width - width) / 2;
    top += (layout.screen_height - height) / 2;
    Logger().debug("Not using letterbox mode, using window size: {}x{}", width, height);
  }

  SetWindowPos(overlay_state.host.overlay_hwnd, nullptr, left, top, width, height,
               SWP_NOZORDER | SWP_NOACTIVATE);

  if (overlay_state.session.mode == OverlayMode::MoveWindow &&
      overlay_state.session.target_window) {
    SetWindowPos(overlay_state.session.target_window, overlay_state.host.overlay_hwnd, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE);
  }
}

auto show_overlay_window_first_time(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  ShowWindow(overlay_state.host.overlay_hwnd, SW_SHOWNA);

  if (overlay_state.session.mode == OverlayMode::MoveWindow) {
    if (auto result = modes::move_window::on_first_frame_shown(state); !result) {
      return result;
    }
  }

  // direct-start 不一定会再收到前台切换事件；首帧显示后主动同步一次焦点状态。
  worker::request_focus_sync(state);
  return {};
}

auto hide_overlay_window(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.host.overlay_hwnd) {
    ShowWindow(overlay_state.host.overlay_hwnd, SW_HIDE);
  }
  overlay_state.session.layout.overlay_window_shown = false;
}

auto send_control_message(HWND overlay_hwnd, UINT message) -> bool {
  if (!overlay_hwnd || !IsWindow(overlay_hwnd)) {
    return false;
  }
  return SendMessageW(overlay_hwnd, message, 0, 0) != 0;
}

auto destroy_overlay_window(core::AppState& state) -> void {
  auto& host = state.overlay->host;
  if (host.overlay_hwnd) {
    DestroyWindow(host.overlay_hwnd);
    host.overlay_hwnd = nullptr;
  }
  UnregisterClassW(kOverlayWindowClassName, GetModuleHandleW(nullptr));
}

}  // namespace features::overlay::host::window
