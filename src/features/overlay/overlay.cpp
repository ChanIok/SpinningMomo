#include "features/overlay/overlay.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/dwmapi.hpp"

#include "core/state/app_state.hpp"
#include "core/state/runtime_info.hpp"
#include "features/overlay/capture.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/interaction.hpp"
#include "features/overlay/rendering.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/threads.hpp"
#include "features/overlay/types.hpp"
#include "features/overlay/window.hpp"
#include "features/settings/state.hpp"
#include "utils/display/display.hpp"
#include "utils/graphics/hdr.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay {
auto send_overlay_control_message(HWND overlay_hwnd, UINT message) -> bool {
  if (!overlay_hwnd || !IsWindow(overlay_hwnd)) {
    return false;
  }

  return SendMessageW(overlay_hwnd, message, 0, 0) != 0;
}

auto cleanup_overlay(core::AppState& state) -> void {
  if (send_overlay_control_message(state.overlay->window.overlay_hwnd,
                                   WM_IMMEDIATE_OVERLAY_CLEANUP)) {
    return;
  }

  capture::cleanup_capture(state);
  rendering::cleanup_rendering(state);

  Logger().info("Overlay cleaned up");
}

auto schedule_overlay_cleanup(core::AppState& state) -> void {
  if (!send_overlay_control_message(state.overlay->window.overlay_hwnd,
                                    WM_SCHEDULE_OVERLAY_CLEANUP)) {
    cleanup_overlay(state);
  }
}

auto is_virtual_display_mode_enabled(const core::AppState& state) -> bool {
  return state.settings && state.settings->raw.window.use_virtual_display_overlay;
}

auto restore_virtual_display_if_needed(core::AppState& state) -> void {
  auto& vd = state.overlay->virtual_display;
  if (vd.saved_mode) {
    if (auto result = utils::display::restore_monitor_mode(*vd.saved_mode); !result) {
      Logger().warn("Failed to restore virtual display mode: {}", result.error());
    }
    vd.saved_mode.reset();
  }
  vd.device_path.clear();
  vd.monitor_info = {};
}

auto prepare_virtual_display_for_size(core::AppState& state,
                                      const utils::display::MonitorInfo& viewing_monitor,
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

  auto& vd = state.overlay->virtual_display;
  if (vd.saved_mode && vd.saved_mode->device_path != device_path) {
    restore_virtual_display_if_needed(state);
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

  // 仅保存首次切换前的原始模式，避免会话内多次切换分辨率覆盖掉初始状态。
  if (fit_result->mode_changed && fit_result->previous_mode && !vd.saved_mode) {
    vd.saved_mode = fit_result->previous_mode;
  }
  vd.device_path = device_path;
  vd.monitor_info = fit_result->monitor_info;
  return fit_result->monitor_info;
}

auto notify_floating_window_shown(core::AppState& state) -> void {
  if (!state.overlay || !state.overlay->running.load(std::memory_order_acquire) ||
      state.overlay->mode != OverlayMode::VirtualDisplay) {
    return;
  }

  if (HWND timer_window = state.overlay->window.timer_window;
      timer_window && IsWindow(timer_window)) {
    PostMessageW(timer_window, WM_FLOATING_WINDOW_SHOWN, 0, 0);
  }
}

auto stop_overlay_runtime(core::AppState& state, bool restore_target_window,
                          bool restore_virtual_display) -> void {
  auto& overlay_state = *state.overlay;

  overlay_state.running.store(false, std::memory_order_release);
  overlay_state.freeze_rendering.store(false, std::memory_order_release);
  overlay_state.freeze_after_first_frame.store(false, std::memory_order_release);
  overlay_state.rendering.create_new_srv = true;

  threads::stop_threads(state);
  capture::stop_capture(state);
  // 先等待钩子与窗口管理线程完全退出，再恢复光标、游戏窗口与虚拟屏分辨率，避免并发竞争。
  threads::wait_for_threads(state);

  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    interaction::return_cursor_to_viewing_monitor(state);
  }

  // 无论调用方后续是否自行重新定位窗口，MoveWindow 模式下叠加层施加的
  // WS_EX_LAYERED（透明）都必须无条件撤销。
  window::restore_target_window_style(state);

  if (restore_target_window) {
    window::restore_game_window(state);
  }

  if (overlay_state.mode == OverlayMode::VirtualDisplay && restore_virtual_display) {
    restore_virtual_display_if_needed(state);
  }

  window::hide_overlay_window(state);
  overlay_state.window.target_window = nullptr;
  overlay_state.rendering.has_scene_frame = false;
  overlay_state.rendering.capture_srv_source = nullptr;
  overlay_state.virtual_display.cursor_state = VirtualCursorState::Inactive;
  overlay_state.virtual_display.draw_cursor.store(false, std::memory_order_release);
  overlay_state.virtual_display.last_observed_cursor_visible = false;
  overlay_state.virtual_display.last_observed_cursor_handle = nullptr;
  overlay_state.virtual_display.last_observed_cursor_pos = {};
  overlay_state.virtual_display.edge_push_left = 0;
  overlay_state.virtual_display.edge_push_right = 0;
  overlay_state.virtual_display.edge_push_top = 0;
  overlay_state.virtual_display.edge_push_bottom = 0;
  overlay_state.virtual_display.applied_clip_rect.reset();
  overlay_state.virtual_display.last_real_clip_rect = {};
  overlay_state.mode = OverlayMode::MoveWindow;

  interaction::cleanup_interaction(state);
}

auto start_overlay(core::AppState& state, HWND target_window,
                   const utils::display::MonitorInfo& monitor_info, bool freeze_after_first_frame)
    -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  if (state.overlay->running.load(std::memory_order_acquire)) {
    Logger().debug("Overlay already running, skipping");
    return {};
  }

  // 检查是否支持捕捉
  if (!state.runtime_info->is_capture_supported) {
    return std::unexpected("Capture not supported on this system");
  }

  if (!target_window || !IsWindow(target_window)) {
    return std::unexpected("Invalid target window");
  }

  // 检查窗口是否最小化
  if (IsIconic(target_window)) {
    return std::unexpected("Target window is minimized");
  }

  auto hdr_info = utils::graphics::hdr::query_monitor_hdr_info(target_window);
  if (!hdr_info) {
    return std::unexpected("Failed to query HDR monitor info: " + hdr_info.error());
  }
  const bool enable_hdr = hdr_info->hdr_active;

  overlay_state.window.target_window = target_window;
  if (overlay_state.rendering.d3d_initialized &&
      overlay_state.rendering.d3d_context.enable_hdr != enable_hdr) {
    rendering::cleanup_rendering(state);
  }
  overlay_state.enable_hdr = enable_hdr;

  const auto& monitor_rect = monitor_info.monitor_rect;
  overlay_state.window.screen_left = monitor_rect.left;
  overlay_state.window.screen_top = monitor_rect.top;
  overlay_state.window.screen_width = utils::display::rect_width(monitor_rect);
  overlay_state.window.screen_height = utils::display::rect_height(monitor_rect);

  overlay_state.mode = is_virtual_display_mode_enabled(state) ? OverlayMode::VirtualDisplay
                                                              : OverlayMode::MoveWindow;
  overlay_state.virtual_display.cursor_state = VirtualCursorState::Inactive;
  overlay_state.virtual_display.draw_cursor.store(false, std::memory_order_release);
  overlay_state.virtual_display.last_relative_x = 0.5;
  overlay_state.virtual_display.last_relative_y = 0.5;
  overlay_state.virtual_display.saved_cursor_speed.reset();
  overlay_state.virtual_display.applied_cursor_speed = 0;
  overlay_state.virtual_display.last_cursor_speed_src_size = {};
  overlay_state.virtual_display.last_cursor_speed_dest_size = {};
  overlay_state.virtual_display.last_observed_cursor_visible = false;
  overlay_state.virtual_display.last_observed_cursor_handle = nullptr;
  overlay_state.virtual_display.last_observed_cursor_pos = {};
  overlay_state.virtual_display.edge_push_left = 0;
  overlay_state.virtual_display.edge_push_right = 0;
  overlay_state.virtual_display.edge_push_top = 0;
  overlay_state.virtual_display.edge_push_bottom = 0;
  overlay_state.virtual_display.applied_clip_rect.reset();
  overlay_state.virtual_display.last_real_clip_rect = {};

  // 检查窗口是否已初始化，如果未初始化则进行初始化
  if (!overlay_state.window.overlay_hwnd) {
    HINSTANCE instance = GetModuleHandle(nullptr);

    if (auto result = window::initialize_overlay_window(state, instance); !result) {
      overlay_state.window.target_window = nullptr;
      return std::unexpected(result.error());
    }
  }
  window::configure_overlay_window_mode(state);

  // 获取窗口尺寸
  auto dimensions_result = geometry::get_window_dimensions(target_window);
  if (!dimensions_result) {
    return std::unexpected(dimensions_result.error());
  }

  auto [width, height] = dimensions_result.value();
  if (width <= 0 || height <= 0) {
    overlay_state.window.target_window = nullptr;
    return std::unexpected(
        std::format("Target window has invalid client dimensions: {}x{}", width, height));
  }
  auto screen_width = utils::display::rect_width(monitor_info.monitor_rect);
  auto screen_height = utils::display::rect_height(monitor_info.monitor_rect);

  // 在非变换场景下，检查是否需要 overlay
  if (!freeze_after_first_frame &&
      !geometry::should_use_overlay(width, height, screen_width, screen_height)) {
    overlay_state.window.target_window = nullptr;
    // 不返回错误，因为游戏窗口在屏幕内，不需要叠加层
    return {};
  }

  // 设置首帧后自动冻结标志
  overlay_state.freeze_after_first_frame.store(freeze_after_first_frame, std::memory_order_release);

  if (!send_overlay_control_message(overlay_state.window.overlay_hwnd, WM_CANCEL_OVERLAY_CLEANUP)) {
    Logger().warn("Failed to cancel pending overlay cleanup");
  }

  overlay_state.interaction.last_game_window_pos.reset();

  // 更新窗口尺寸
  window::set_overlay_window_size(state, width, height);

  // 初始化渲染系统（仅在未初始化时）
  if (!overlay_state.rendering.d3d_initialized) {
    if (auto result = rendering::initialize_rendering(state); !result) {
      return std::unexpected(result.error());
    }
  }

  overlay_state.running.store(true, std::memory_order_release);  // 设置运行状态为true

  // 初始化捕获
  if (auto result = capture::initialize_capture(state, target_window, width, height); !result) {
    overlay_state.running.store(false, std::memory_order_release);
    return std::unexpected(result.error());
  }

  // 启动捕获
  if (auto result = capture::start_capture(state); !result) {
    overlay_state.running.store(false, std::memory_order_release);
    return std::unexpected(result.error());
  }

  // 启动线程（只启动钩子和窗口管理线程）
  if (auto result = threads::start_threads(state); !result) {
    overlay_state.running.store(
        false, std::memory_order_release);  // 如果线程启动失败，设置运行状态为false
    return std::unexpected(result.error());
  }

  return {};
}

auto stop_overlay(core::AppState& state, bool restore_target_window, bool restore_virtual_display)
    -> void {
  Logger().debug("Stopping overlay");

  stop_overlay_runtime(state, restore_target_window, restore_virtual_display);
  schedule_overlay_cleanup(state);

  Logger().debug("Overlay stopped");
}

auto freeze_overlay(core::AppState& state) -> void {
  state.overlay->freeze_rendering.store(true, std::memory_order_release);
  Logger().debug("Overlay frozen");
}

auto unfreeze_overlay(core::AppState& state) -> void {
  state.overlay->freeze_rendering.store(false, std::memory_order_release);
  state.overlay->freeze_after_first_frame.store(false, std::memory_order_release);
  Logger().debug("Overlay unfrozen");
}

auto set_letterbox_mode(core::AppState& state, bool enabled) -> void {
  state.overlay->window.use_letterbox_mode = enabled;
}

}  // namespace features::overlay
