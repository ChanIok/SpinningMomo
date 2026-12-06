#include "features/preview/window.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/dwmapi.hpp"

#include "core/state/app_state.hpp"
#include "features/preview/capture.hpp"
#include "features/preview/interaction.hpp"
#include "features/preview/preview.hpp"
#include "features/preview/rendering.hpp"
#include "features/preview/state.hpp"
#include "features/preview/types.hpp"
#include "ui/floating_window/floating_window.hpp"
#include "utils/display/display.hpp"
#include "utils/logger/logger.hpp"

namespace features::preview::window {

namespace {

auto update_dpi_scaling(PreviewState& preview, UINT new_dpi) -> void {
  std::scoped_lock lock(preview.viewport_mutex);
  preview.dpi_sizes.dpi = new_dpi;
  const double scale = static_cast<double>(new_dpi) / 96.0;
  preview.dpi_sizes.drag_bar_height =
      static_cast<int>(DpiDependentSizes::BASE_DRAG_BAR_HEIGHT * scale);
  preview.dpi_sizes.border_width = static_cast<int>(DpiDependentSizes::BASE_BORDER_WIDTH * scale);
  preview.dpi_sizes.viewport_line_width =
      static_cast<int>(DpiDependentSizes::BASE_VIEWPORT_LINE_WIDTH * scale);
}

auto handle_size(core::AppState& state, HWND hwnd, WPARAM wParam) -> LRESULT {
  if (!state.preview->rendering_resources.initialized.load(std::memory_order_acquire)) {
    return 0;
  }
  if (wParam == SIZE_MINIMIZED) {
    return 0;
  }

  RECT client_rect{};
  GetClientRect(hwnd, &client_rect);
  const int width = client_rect.right - client_rect.left;
  const int height = client_rect.bottom - client_rect.top;
  if (width <= 0 || height <= 0) {
    return 0;
  }

  state.preview->size.ideal_size = std::max(width, height);
  state.preview->size.window_width = width;
  state.preview->size.window_height = height;

  if (auto result = rendering::resize_rendering(state, width, height); !result) {
    Logger().error("Failed to resize preview rendering: {}", result.error());
    if (state.preview->running.load(std::memory_order_acquire)) {
      fail_preview(state, result.error());
    }
  }
  return 0;
}

auto handle_dpi_changed(core::AppState& state, HWND hwnd, WPARAM wParam, LPARAM lParam) -> LRESULT {
  const UINT new_dpi = HIWORD(wParam);
  update_dpi_scaling(*state.preview, new_dpi);

  const auto* suggested_rect = reinterpret_cast<const RECT*>(lParam);
  SetWindowPos(hwnd, nullptr, suggested_rect->left, suggested_rect->top,
               suggested_rect->right - suggested_rect->left,
               suggested_rect->bottom - suggested_rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
  return 0;
}

auto handle_control_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                            LPARAM lParam) -> std::pair<bool, LRESULT> {
  switch (message) {
    case WM_PREVIEW_CAPTURE_SIZE_CHANGED: {
      // WGC 回调只报告尺寸；帧池与预览窗口尺寸由窗口线程统一调整。
      if (wParam == state.preview->capture_state.generation.load(std::memory_order_acquire)) {
        const auto extent = static_cast<std::uint64_t>(lParam);
        const int width = static_cast<int>(extent >> 32);
        const int height = static_cast<int>(extent & 0xffffffffu);
        if (auto result = capture::queue_resize(state, width, height); !result) {
          fail_preview(state, result.error());
        }
      }
      return {true, 0};
    }

    case WM_PREVIEW_CAPTURE_FAILED: {
      // 忽略旧会话的迟到失败通知。
      if (wParam == state.preview->capture_state.generation.load(std::memory_order_acquire) &&
          state.preview->running.load(std::memory_order_acquire)) {
        stop_preview(state);
        ui::floating_window::request_repaint(state);
      }
      return {true, 0};
    }

    case WM_SIZE:
      return {true, handle_size(state, hwnd, wParam)};

    case WM_DPICHANGED:
      return {true, handle_dpi_changed(state, hwnd, wParam, lParam)};

    case WM_ERASEBKGND:
      // 由 D3D11 SwapChain 全客户区绘制，跳过 GDI 擦除避免缩放白闪。
      return {true, 1};

    case WM_PAINT: {
      PAINTSTRUCT ps{};
      BeginPaint(hwnd, &ps);
      EndPaint(hwnd, &ps);
      return {true, 0};
    }

    case WM_TIMER: {
      if (wParam == TIMER_ID_CAPTURE_RESIZE) {
        KillTimer(hwnd, TIMER_ID_CAPTURE_RESIZE);
        if (auto result = capture::apply_pending_resize(state); !result) {
          fail_preview(state, result.error());
        }
        return {true, 0};
      }

      if (wParam == TIMER_ID_PREVIEW_CLEANUP) {
        KillTimer(hwnd, TIMER_ID_PREVIEW_CLEANUP);
        // KillTimer 不会移除已经排队的 WM_TIMER；快速重开后不能清理新会话。
        if (state.preview->running.load(std::memory_order_acquire)) {
          return {true, 0};
        }
        capture::cleanup_capture(state);
        rendering::cleanup_rendering(state);
        Logger().info("Preview resources cleaned up");
        return {true, 0};
      }

      return {false, 0};
    }

    case WM_DESTROY: {
      state.preview->running.store(false, std::memory_order_release);
      capture::cleanup_capture(state);
      rendering::cleanup_rendering(state);
      interaction::cancel_interaction(state);
      KillTimer(hwnd, TIMER_ID_PREVIEW_CLEANUP);
      return {true, 0};
    }

    default:
      return {false, 0};
  }
}

LRESULT CALLBACK preview_window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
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

  if (auto [handled, result] = handle_control_message(*state, hwnd, message, wParam, lParam);
      handled) {
    return result;
  }

  if (auto [handled, result] =
          interaction::handle_interaction_message(*state, hwnd, message, wParam, lParam);
      handled) {
    return result;
  }

  return DefWindowProcW(hwnd, message, wParam, lParam);
}

auto register_preview_window_class(HINSTANCE instance) -> bool {
  WNDCLASSEXW existing{};
  if (GetClassInfoExW(instance, PREVIEW_WINDOW_CLASS, &existing)) {
    return true;
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(WNDCLASSEXW);
  wc.lpfnWndProc = preview_window_proc;
  wc.hInstance = instance;
  wc.lpszClassName = PREVIEW_WINDOW_CLASS;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = nullptr;
  wc.style = CS_HREDRAW | CS_VREDRAW;

  return RegisterClassExW(&wc) != 0;
}

auto create_preview_window(HINSTANCE instance, int width, int height, core::AppState* state)
    -> HWND {
  return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, PREVIEW_WINDOW_CLASS,
                         L"PreviewWindow", WS_POPUP, 0, 0, width, height, nullptr, nullptr,
                         instance, state);
}

auto setup_window_appearance(HWND hwnd) -> void {
  SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);

  MARGINS margins = {1, 1, 1, 1};
  DwmExtendFrameIntoClientArea(hwnd, &margins);

  DWMNCRENDERINGPOLICY policy = DWMNCRP_ENABLED;
  DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));

  BOOL value = TRUE;
  DwmSetWindowAttribute(hwnd, DWMWA_ALLOW_NCPAINT, &value, sizeof(value));

  DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUNDSMALL;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
}

auto create_window(HINSTANCE instance, core::AppState& state) -> std::expected<HWND, std::string> {
  if (!register_preview_window_class(instance)) {
    return std::unexpected("Failed to register preview window class");
  }

  constexpr int kInitialPreviewSize = 540;
  HWND hwnd = create_preview_window(instance, kInitialPreviewSize, kInitialPreviewSize, &state);
  if (!hwnd) {
    return std::unexpected("Failed to create preview window");
  }

  setup_window_appearance(hwnd);
  return hwnd;
}

}  // namespace

auto set_preview_window_size(core::AppState& state, int capture_width, int capture_height) -> void {
  if (!state.preview || capture_width <= 0 || capture_height <= 0) {
    return;
  }

  auto& preview = *state.preview;

  bool has_screen_rect = false;
  RECT screen_rect{};
  {
    std::scoped_lock lock(preview.viewport_mutex);
    has_screen_rect = preview.has_screen_rect;
    screen_rect = preview.screen_rect;
  }

  if (preview.is_first_show && has_screen_rect) {
    const int screen_width = utils::display::rect_width(screen_rect);
    const int screen_height = utils::display::rect_height(screen_rect);
    preview.size.min_ideal_size = std::min(screen_width, screen_height) / 10;
    preview.size.max_ideal_size = std::max(screen_width, screen_height);
    preview.size.ideal_size = screen_height / 2;
  }

  preview.size.aspect_ratio = static_cast<float>(capture_height) / capture_width;

  if (preview.size.aspect_ratio >= 1.0f) {
    preview.size.window_height = preview.size.ideal_size;
    preview.size.window_width =
        static_cast<int>(preview.size.window_height / preview.size.aspect_ratio);
  } else {
    preview.size.window_width = preview.size.ideal_size;
    preview.size.window_height =
        static_cast<int>(preview.size.window_width * preview.size.aspect_ratio);
  }

  if (preview.is_first_show) {
    preview.is_first_show = false;
    int left = 20;
    int top = 20;
    if (has_screen_rect) {
      left = screen_rect.left + 20;
      top = screen_rect.top + 20;
    }
    SetWindowPos(preview.hwnd, nullptr, left, top, preview.size.window_width,
                 preview.size.window_height, SWP_NOZORDER | SWP_NOACTIVATE);
  } else {
    SetWindowPos(preview.hwnd, nullptr, 0, 0, preview.size.window_width, preview.size.window_height,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

auto initialize_preview_window(core::AppState& state, HINSTANCE instance)
    -> std::expected<void, std::string> {
  auto window_result = create_window(instance, state);
  if (!window_result) {
    return std::unexpected(window_result.error());
  }

  auto& preview = *state.preview;
  preview.hwnd = window_result.value();
  preview.is_first_show = true;

  HDC hdc = GetDC(nullptr);
  const UINT dpi = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX)) : 96;
  if (hdc) {
    ReleaseDC(nullptr, hdc);
  }
  update_dpi_scaling(preview, dpi);

  // 这些值会在首次显示时按调用方传入的工作屏幕重写。
  preview.size.min_ideal_size = 108;
  preview.size.max_ideal_size = 1920;
  preview.size.ideal_size = 540;

  return {};
}

auto show_preview_window(core::AppState& state) -> void {
  if (state.preview->hwnd) {
    ShowWindow(state.preview->hwnd, SW_SHOW);
  }
}

auto hide_preview_window(core::AppState& state) -> void {
  if (state.preview->hwnd) {
    ShowWindow(state.preview->hwnd, SW_HIDE);
  }
}

}  // namespace features::preview::window
