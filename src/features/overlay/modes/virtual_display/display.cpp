#include "features/overlay/modes/virtual_display/display.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/state.hpp"
#include "features/settings/state.hpp"
#include "utils/display/display.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::modes::virtual_display::display {

auto prepare_for_size(core::AppState& state, const utils::display::MonitorInfo& viewing_monitor,
                      int required_width, int required_height)
    -> std::expected<utils::display::MonitorInfo, std::string> {
  if (!state.settings) {
    return std::unexpected{"Settings state is not initialized."};
  }

  const auto& device_path = state.settings->raw.window.virtual_display_device_path;
  if (device_path.empty()) {
    return std::unexpected{
        "Virtual display overlay is enabled, but no virtual display is selected in settings."};
  }

  auto& env = state.overlay->virtual_display_env;
  if (env.saved_mode && env.saved_mode->device_path != device_path) {
    restore_if_needed(state);
  }

  auto current_virtual = utils::display::get_monitor_by_device_path(device_path);
  if (!current_virtual) {
    return std::unexpected{current_virtual.error()};
  }

  if (utils::display::are_rects_equal(viewing_monitor.monitor_rect,
                                      current_virtual->monitor_rect)) {
    return std::unexpected{
        "Virtual display cannot be the same monitor as the target viewing display."};
  }

  auto fit_result =
      utils::display::ensure_monitor_fits_size(device_path, required_width, required_height);
  if (!fit_result) {
    return std::unexpected{fit_result.error()};
  }

  // 仅保存首次切换前的原始模式，避免会话内多次切换分辨率覆盖初始状态。
  if (fit_result->mode_changed && fit_result->previous_mode && !env.saved_mode) {
    env.saved_mode = fit_result->previous_mode;
  }
  env.device_path = device_path;
  env.monitor_info = fit_result->monitor_info;
  return fit_result->monitor_info;
}

auto restore_if_needed(core::AppState& state) -> void {
  auto& env = state.overlay->virtual_display_env;
  if (env.saved_mode) {
    if (auto result = utils::display::restore_monitor_mode(*env.saved_mode); !result) {
      Logger().warn("Failed to restore virtual display mode: {}", result.error());
    }
    env.saved_mode.reset();
  }
  env.device_path.clear();
  env.monitor_info = {};
}

auto restore_game_window_to_viewing_monitor(core::AppState& state) -> void {
  auto& session = state.overlay->session;
  HWND target = session.target_window;
  if (!target || !IsWindow(target)) {
    return;
  }

  auto dimensions = geometry::get_window_dimensions(target);
  if (!dimensions) {
    return;
  }

  auto [width, height] = *dimensions;
  if (width <= 0 || height <= 0) {
    return;
  }

  const auto& layout = session.layout;
  const int screen_left = layout.screen_left;
  const int screen_top = layout.screen_top;
  const int screen_width = layout.screen_width;
  const int screen_height = layout.screen_height;
  const int left = screen_left + (screen_width - width) / 2;
  const int top = screen_top + (screen_height - height) / 2;

  const RECT viewing_rect{screen_left, screen_top, screen_left + screen_width,
                          screen_top + screen_height};
  const UINT dpi_before = GetDpiForWindow(target);
  const HMONITOR monitor_before = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
  const HMONITOR target_monitor = MonitorFromRect(&viewing_rect, MONITOR_DEFAULTTONEAREST);
  const bool crossing_monitor =
      monitor_before != nullptr && target_monitor != nullptr && monitor_before != target_monitor;
  const UINT target_dpi =
      crossing_monitor ? utils::display::get_monitor_effective_dpi(target_monitor) : 0;
  const bool crossing_dpi =
      crossing_monitor && dpi_before != 0 && target_dpi != 0 && dpi_before != target_dpi;

  LONG style = GetWindowLongW(target, GWL_STYLE);
  if (crossing_dpi && ((style & WS_POPUP) != 0)) {
    // 跨 DPI 迁回展示屏时先切到有边框样式过渡，避免 UE5 无边框窗口因 WM_DPICHANGED 塌陷成 0x0。
    const LONG transit_style = (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW;
    SetWindowLongW(target, GWL_STYLE, transit_style);

    const int transit_w = std::min(width, screen_width);
    const int transit_h = std::min(height, screen_height);
    const int transit_left = screen_left + (screen_width - transit_w) / 2;
    const int transit_top = screen_top + (screen_height - transit_h) / 2;
    SetWindowPos(target, HWND_TOP, transit_left, transit_top, transit_w, transit_h,
                 SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    SetWindowLongW(target, GWL_STYLE, style);
    SetWindowPos(target, HWND_TOP, left, top, width, height,
                 SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  } else {
    SetWindowPos(target, HWND_TOP, left, top, 0, 0,
                 SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE);
  }

  SetForegroundWindow(target);
}

}  // namespace features::overlay::modes::virtual_display::display
