#include "features/overlay/window.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/dwmapi.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/interaction.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::window {

// 窗口过程 - 使用GWLP_USERDATA模式获取状态
LRESULT CALLBACK overlay_window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  core::AppState* state = nullptr;

  if (message == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCT*>(lParam);
    state = reinterpret_cast<core::AppState*>(cs->lpCreateParams);
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  } else {
    state = reinterpret_cast<core::AppState*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  }

  if (!state) {
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }

  // 调用交互模块处理消息
  auto [handled, result] =
      interaction::handle_overlay_message(*state, hwnd, message, wParam, lParam);
  if (handled) {
    return result;
  }

  return DefWindowProcW(hwnd, message, wParam, lParam);
}

auto register_overlay_window_class(HINSTANCE instance) -> std::expected<void, std::string> {
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(WNDCLASSEXW);
  wc.lpfnWndProc = overlay_window_proc;
  wc.hInstance = instance;
  wc.lpszClassName = L"OverlayWindowClass";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);

  if (!RegisterClassExW(&wc)) {
    DWORD error = GetLastError();
    return std::unexpected(
        std::format("Failed to register overlay window class. Error: {}", error));
  }

  return {};
}

auto unregister_overlay_window_class(HINSTANCE instance) -> void {
  UnregisterClassW(L"OverlayWindowClass", instance);
}

auto create_overlay_window(HINSTANCE instance, core::AppState& state)
    -> std::expected<HWND, std::string> {
  auto& overlay_state = *state.overlay;
  if (overlay_state.window.screen_width <= 0 || overlay_state.window.screen_height <= 0) {
    return std::unexpected{"Overlay screen metrics are not initialized."};
  }

  HWND hwnd = CreateWindowExW(WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                                  WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP,
                              L"OverlayWindowClass", L"Overlay Window", WS_POPUP,
                              overlay_state.window.screen_left, overlay_state.window.screen_top,
                              overlay_state.window.screen_width, overlay_state.window.screen_height,
                              nullptr, nullptr, instance, &state);

  if (!hwnd) {
    DWORD error = GetLastError();
    auto error_msg = std::format("Failed to create overlay window. Error: {}", error);
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  }

  overlay_state.window.overlay_hwnd = hwnd;
  Logger().info("Overlay window created successfully");
  return hwnd;
}

auto set_window_layered_attributes(HWND hwnd) -> std::expected<void, std::string> {
  if (!SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)) {
    DWORD error = GetLastError();
    return std::unexpected(
        std::format("Failed to set layered window attributes. Error: {}", error));
  }
  return {};
}

auto initialize_overlay_window(core::AppState& state, HINSTANCE instance)
    -> std::expected<void, std::string> {
  // 注册窗口类
  if (auto result = register_overlay_window_class(instance); !result) {
    return std::unexpected(result.error());
  }

  // 创建窗口
  if (auto result = create_overlay_window(instance, state); !result) {
    unregister_overlay_window_class(instance);
    return std::unexpected(result.error());
  }

  return {};
}

auto hide_overlay_window(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.window.overlay_hwnd) {
    ShowWindow(overlay_state.window.overlay_hwnd, SW_HIDE);
  }

  overlay_state.window.overlay_window_shown = false;
}

auto set_overlay_window_size(core::AppState& state, int game_width, int game_height) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.window.screen_width <= 0 || overlay_state.window.screen_height <= 0) {
    Logger().error("Overlay screen metrics are not initialized");
    return;
  }

  // 缓存游戏窗口尺寸
  overlay_state.window.cached_game_width = game_width;
  overlay_state.window.cached_game_height = game_height;

  // 计算叠加层窗口尺寸
  if (overlay_state.window.use_letterbox_mode) {
    overlay_state.window.window_width = overlay_state.window.screen_width;
    overlay_state.window.window_height = overlay_state.window.screen_height;
  } else {
    auto [window_width, window_height] = geometry::calculate_overlay_dimensions(
        game_width, game_height, overlay_state.window.screen_width,
        overlay_state.window.screen_height);

    overlay_state.window.window_width = window_width;
    overlay_state.window.window_height = window_height;
  }

  // 计算窗口大小和位置 - 在letterbox模式下，overlay窗口始终是全屏的
  int screen_width = overlay_state.window.screen_width;
  int screen_height = overlay_state.window.screen_height;
  int left = overlay_state.window.screen_left;
  int top = overlay_state.window.screen_top;
  int width = screen_width;
  int height = screen_height;

  // 在非letterbox模式下使用居中窗口
  if (!overlay_state.window.use_letterbox_mode) {
    width = overlay_state.window.window_width;
    height = overlay_state.window.window_height;
    left += (screen_width - width) / 2;
    top += (screen_height - height) / 2;
    Logger().debug("Not using letterbox mode, using window size: {}x{}", width, height);
  } else {
    Logger().debug("Using letterbox mode, using full screen size: {}x{}", width, height);
  }

  SetWindowPos(overlay_state.window.overlay_hwnd, nullptr, left, top, width, height,
               SWP_NOZORDER | SWP_NOACTIVATE);

  // 虚拟屏模式下游戏窗口不在物理屏上，无需把它压到 overlay 后方。
  if (overlay_state.mode == OverlayMode::MoveWindow && overlay_state.window.target_window) {
    SetWindowPos(overlay_state.window.target_window, overlay_state.window.overlay_hwnd, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE);
  }
}

auto configure_overlay_window_mode(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  HWND hwnd = overlay_state.window.overlay_hwnd;
  if (!hwnd || !IsWindow(hwnd)) {
    return;
  }

  LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    // 虚拟屏模式下允许 overlay 接收点击，用于在游戏失焦时点击画面切入游戏。
    ex_style &= ~WS_EX_TRANSPARENT;
  } else {
    ex_style |= WS_EX_TRANSPARENT;
  }
  SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);
  SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

auto destroy_overlay_window(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.window.overlay_hwnd) {
    DestroyWindow(overlay_state.window.overlay_hwnd);
    overlay_state.window.overlay_hwnd = nullptr;
  }
}

auto show_overlay_window_first_time(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  // 显示叠加层窗口
  ShowWindow(overlay_state.window.overlay_hwnd, SW_SHOWNA);

  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    // 虚拟屏模式下游戏常驻在虚拟屏，不需要把目标窗口设为透明分层窗口。
    return {};
  }

  // 添加分层窗口样式到目标窗口
  LONG exStyle = GetWindowLong(overlay_state.window.target_window, GWL_EXSTYLE);
  SetWindowLong(overlay_state.window.target_window, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);

  // 设置透明度 (透明度1，但仍可点击)
  if (!SetLayeredWindowAttributes(overlay_state.window.target_window, 0, 1, LWA_ALPHA)) {
    DWORD error = GetLastError();
    return std::unexpected(
        std::format("Failed to set layered window attributes. Error: {}", error));
  }

  Logger().debug("Set target window layered");
  return {};
}

auto restore_game_window(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (!overlay_state.window.target_window || !IsWindow(overlay_state.window.target_window)) return;

  if (overlay_state.mode == OverlayMode::MoveWindow) {
    // 移除分层窗口样式
    LONG ex_style = GetWindowLong(overlay_state.window.target_window, GWL_EXSTYLE);
    SetWindowLong(overlay_state.window.target_window, GWL_EXSTYLE, ex_style & ~WS_EX_LAYERED);
  }

  // 获取窗口尺寸
  auto dimensions_result = geometry::get_window_dimensions(overlay_state.window.target_window);
  if (!dimensions_result) {
    return;
  }

  auto [width, height] = dimensions_result.value();

  int left = overlay_state.window.screen_left + (overlay_state.window.screen_width - width) / 2;
  int top = overlay_state.window.screen_top + (overlay_state.window.screen_height - height) / 2;
  SetWindowPos(overlay_state.window.target_window, HWND_TOP, left, top, 0, 0,
               SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE);

  SetForegroundWindow(overlay_state.window.target_window);
}

}  // namespace features::overlay::window
