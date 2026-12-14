#include "features/overlay/overlay.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "core/state/runtime_info.hpp"
#include "features/composition_guides/window.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/host/capture.hpp"
#include "features/overlay/host/renderer.hpp"
#include "features/overlay/host/window.hpp"
#include "features/overlay/modes/move_window.hpp"
#include "features/overlay/modes/virtual_display/cursor_router.hpp"
#include "features/overlay/modes/virtual_display/display.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "features/overlay/worker.hpp"
#include "features/settings/state.hpp"
#include "utils/display/display.hpp"
#include "utils/graphics/hdr.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay {

namespace {

// 统一重置单次运行会话态（要求工作线程已完全退出）。
auto reset_session(SessionState& session) -> void {
  session.mode = OverlayMode::MoveWindow;
  session.target_window = nullptr;
  session.layout = {};
  session.last_frame_width.store(0, std::memory_order_release);
  session.last_frame_height.store(0, std::memory_order_release);
  session.worker.thread_id.store(0, std::memory_order_release);
  session.worker.message_hwnd.store(nullptr, std::memory_order_release);
  session.worker.foreground_hook = nullptr;
  session.worker.target_destroy_hook = nullptr;
  session.worker.game_process_id = 0;
  session.worker.is_game_focused = false;
  session.move_window = {};
  session.virtual_display = {};
  session.draw_virtual_cursor.store(false, std::memory_order_release);
  session.running.store(false, std::memory_order_release);
  session.is_transforming.store(false, std::memory_order_release);
  session.freeze_rendering.store(false, std::memory_order_release);
  session.freeze_after_first_frame.store(false, std::memory_order_release);
}

auto schedule_overlay_cleanup(core::AppState& state) -> void {
  if (!host::window::send_control_message(state.overlay->host.overlay_hwnd,
                                          WM_SCHEDULE_OVERLAY_CLEANUP)) {
    cleanup_overlay(state);
  }
}

auto stop_overlay_runtime(core::AppState& state, bool restore_target_window,
                          bool restore_virtual_display) -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;
  const OverlayMode active_mode = session.mode;

  session.running.store(false, std::memory_order_release);
  session.freeze_rendering.store(false, std::memory_order_release);
  session.freeze_after_first_frame.store(false, std::memory_order_release);
  overlay_state.host.create_new_srv = true;

  worker::stop_worker(state);
  host::capture::stop_capture(state);
  // 等待后台交互线程完全退出，再恢复光标、游戏窗口与虚拟屏分辨率，避免并发竞争。
  worker::wait_for_worker(state);

  if (active_mode == OverlayMode::MoveWindow) {
    // MoveWindow 模式下施加到目标窗口的 WS_EX_LAYERED 透明样式必须无条件撤销。
    modes::move_window::restore_target_window_style(state);
    if (restore_target_window) {
      modes::move_window::restore_game_window(state);
    }
    modes::move_window::cleanup(state);
  } else {
    modes::virtual_display::cursor_router::return_cursor_to_viewing_monitor(state);
    modes::virtual_display::cursor_router::cleanup(state);
    if (restore_target_window) {
      modes::virtual_display::display::restore_game_window_to_viewing_monitor(state);
    }
  }

  if (restore_virtual_display) {
    modes::virtual_display::display::restore_if_needed(state);
  }

  host::window::hide_overlay_window(state);
  overlay_state.host.has_scene_frame = false;
  overlay_state.host.capture_srv_source = nullptr;

  reset_session(session);
  composition_guides::window::sync(state);
}

}  // namespace

auto is_virtual_display_mode_enabled(const core::AppState& state) -> bool {
  return state.settings && state.settings->raw.window.use_virtual_display_overlay;
}

auto is_running(const core::AppState& state) -> bool {
  return state.overlay && state.overlay->session.running.load(std::memory_order_acquire);
}

auto is_rendering_frozen(const core::AppState& state) -> bool {
  return state.overlay && state.overlay->session.freeze_rendering.load(std::memory_order_acquire);
}

auto is_transforming(const core::AppState& state) -> bool {
  return state.overlay && state.overlay->session.is_transforming.load(std::memory_order_acquire);
}

auto is_virtual_display_active(const core::AppState& state) -> bool {
  return is_running(state) && state.overlay->session.mode == OverlayMode::VirtualDisplay;
}

auto prepare_virtual_display_for_size(core::AppState& state,
                                      const utils::display::MonitorInfo& viewing_monitor,
                                      int required_width, int required_height)
    -> std::expected<utils::display::MonitorInfo, std::string> {
  return modes::virtual_display::display::prepare_for_size(state, viewing_monitor, required_width,
                                                           required_height);
}

auto restore_virtual_display_if_needed(core::AppState& state) -> void {
  modes::virtual_display::display::restore_if_needed(state);
}

auto cleanup_overlay(core::AppState& state) -> void {
  if (host::window::send_control_message(state.overlay->host.overlay_hwnd,
                                         WM_IMMEDIATE_OVERLAY_CLEANUP)) {
    return;
  }

  host::capture::cleanup_capture(state);
  host::renderer::cleanup_rendering(state);
  Logger().info("Overlay cleaned up");
}

auto notify_floating_window_shown(core::AppState& state) -> void {
  if (!is_virtual_display_active(state)) {
    return;
  }
  worker::post_floating_window_shown(state);
}

auto start_overlay(core::AppState& state, HWND target_window,
                   const utils::display::MonitorInfo& monitor_info, bool freeze_after_first_frame)
    -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  auto& host = overlay_state.host;
  auto& session = overlay_state.session;

  if (session.running.load(std::memory_order_acquire)) {
    Logger().debug("Overlay already running, skipping");
    return {};
  }

  if (!state.runtime_info->is_capture_supported) {
    return std::unexpected("Capture not supported on this system");
  }

  if (!target_window || !IsWindow(target_window)) {
    return std::unexpected("Invalid target window");
  }

  if (IsIconic(target_window)) {
    return std::unexpected("Target window is minimized");
  }

  auto hdr_info = utils::graphics::hdr::query_monitor_hdr_info(target_window);
  if (!hdr_info) {
    return std::unexpected("Failed to query HDR monitor info: " + hdr_info.error());
  }
  const bool enable_hdr = hdr_info->hdr_active;

  if (host.d3d_initialized && host.d3d_context.enable_hdr != enable_hdr) {
    host::renderer::cleanup_rendering(state);
  }
  host.enable_hdr = enable_hdr;

  // 每次启动先完整清零会话态，避免残留脏字段。
  reset_session(session);
  session.mode = is_virtual_display_mode_enabled(state) ? OverlayMode::VirtualDisplay
                                                        : OverlayMode::MoveWindow;
  session.target_window = target_window;

  const auto& monitor_rect = monitor_info.monitor_rect;
  session.layout.screen_left = monitor_rect.left;
  session.layout.screen_top = monitor_rect.top;
  session.layout.screen_width = utils::display::rect_width(monitor_rect);
  session.layout.screen_height = utils::display::rect_height(monitor_rect);

  if (auto result = host::window::ensure_overlay_window(state); !result) {
    reset_session(session);
    return std::unexpected(result.error());
  }
  host::window::configure_overlay_window_mode(state);

  auto dimensions_result = geometry::get_window_dimensions(target_window);
  if (!dimensions_result) {
    reset_session(session);
    return std::unexpected(dimensions_result.error());
  }

  auto [width, height] = dimensions_result.value();
  if (width <= 0 || height <= 0) {
    reset_session(session);
    return std::unexpected(
        std::format("Target window has invalid client dimensions: {}x{}", width, height));
  }

  // 非变换场景下，游戏窗口未超出屏幕则无需启动叠加层。
  if (!freeze_after_first_frame &&
      !geometry::should_use_overlay(width, height, session.layout.screen_width,
                                    session.layout.screen_height)) {
    reset_session(session);
    return {};
  }

  // freeze_after_first_frame 仅用于窗口变换遮罩场景。
  session.is_transforming.store(freeze_after_first_frame, std::memory_order_release);
  session.freeze_after_first_frame.store(freeze_after_first_frame, std::memory_order_release);

  if (!host::window::send_control_message(host.overlay_hwnd, WM_CANCEL_OVERLAY_CLEANUP)) {
    Logger().warn("Failed to cancel pending overlay cleanup");
  }

  host::window::apply_window_layout(state, width, height);

  if (!host.d3d_initialized) {
    if (auto result = host::renderer::initialize_rendering(state); !result) {
      reset_session(session);
      return std::unexpected(result.error());
    }
  }

  session.running.store(true, std::memory_order_release);
  composition_guides::window::sync(state);

  if (auto result = host::capture::initialize_capture(state, target_window, width, height);
      !result) {
    stop_overlay_runtime(state, false, false);
    return std::unexpected(result.error());
  }

  if (auto result = host::capture::start_capture(state); !result) {
    stop_overlay_runtime(state, false, false);
    return std::unexpected(result.error());
  }

  if (auto result = worker::start_worker(state); !result) {
    stop_overlay_runtime(state, false, false);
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
  state.overlay->session.freeze_rendering.store(true, std::memory_order_release);
  Logger().debug("Overlay frozen");
}

auto unfreeze_overlay(core::AppState& state) -> void {
  state.overlay->session.freeze_rendering.store(false, std::memory_order_release);
  state.overlay->session.freeze_after_first_frame.store(false, std::memory_order_release);
  Logger().debug("Overlay unfrozen");
}

auto set_letterbox_mode(core::AppState& state, bool enabled) -> void {
  auto& overlay_state = *state.overlay;
  overlay_state.use_letterbox_mode = enabled;

  if (overlay_state.session.running.load(std::memory_order_acquire) &&
      overlay_state.host.overlay_hwnd && IsWindow(overlay_state.host.overlay_hwnd)) {
    PostMessageW(overlay_state.host.overlay_hwnd, WM_REFRESH_LAYOUT, 0, 0);
  }
}

auto begin_window_transform(core::AppState& state, HWND target_window,
                            const utils::display::MonitorInfo& viewing_monitor, int target_width,
                            int target_height) -> bool {
  auto& overlay_state = *state.overlay;
  if (!overlay_state.enabled) {
    return false;
  }

  const auto& screen = viewing_monitor.monitor_rect;
  const int screen_w = utils::display::rect_width(screen);
  const int screen_h = utils::display::rect_height(screen);
  const OverlayMode expected_mode = is_virtual_display_mode_enabled(state)
                                        ? OverlayMode::VirtualDisplay
                                        : OverlayMode::MoveWindow;

  const auto& layout = overlay_state.session.layout;
  if (is_running(state) && (overlay_state.session.mode != expected_mode ||
                            layout.screen_left != screen.left || layout.screen_top != screen.top ||
                            layout.screen_width != screen_w || layout.screen_height != screen_h)) {
    // 展示屏或叠加层模式已变更：停止旧会话，再按本次配置重新启动。
    stop_overlay(state);
  }

  const bool will_need_overlay =
      geometry::should_use_overlay(target_width, target_height, screen_w, screen_h);

  if (is_running(state)) {
    // 虚拟屏模式下目标尺寸已回到展示屏内：先停叠加层捕获并归还光标/隐藏叠加层，
    // 暂留虚拟屏分辨率，待游戏窗口迁回展示屏后再由 finish_window_transform 恢复虚拟屏。
    if (overlay_state.session.mode == OverlayMode::VirtualDisplay && !will_need_overlay) {
      stop_overlay(state, false, false);
      return false;
    }

    overlay_state.session.is_transforming.store(true, std::memory_order_release);
    freeze_overlay(state);
    return false;
  }

  if (will_need_overlay) {
    auto start_result = start_overlay(state, target_window, viewing_monitor, true);
    if (start_result) {
      return true;
    }
    Logger().error("Failed to start overlay before window transform: {}", start_result.error());
    overlay_state.session.is_transforming.store(false, std::memory_order_release);
  }

  return false;
}

auto abort_window_transform(core::AppState& state) -> void {
  state.overlay->session.is_transforming.store(false, std::memory_order_release);
  if (is_running(state)) {
    unfreeze_overlay(state);
  } else {
    restore_virtual_display_if_needed(state);
  }
}

auto finish_window_transform(core::AppState& state, HWND target_window,
                             const utils::display::MonitorInfo& viewing_monitor) -> void {
  auto& session = state.overlay->session;
  if (session.is_transforming.load(std::memory_order_acquire)) {
    auto dimensions = geometry::get_window_dimensions(target_window);
    const int screen_w = utils::display::rect_width(viewing_monitor.monitor_rect);
    const int screen_h = utils::display::rect_height(viewing_monitor.monitor_rect);
    const bool still_needs_overlay =
        dimensions &&
        geometry::should_use_overlay(dimensions->first, dimensions->second, screen_w, screen_h);

    // 先结束 transform 状态再解冻，确保解冻后首帧新尺寸能被正常消费。
    session.is_transforming.store(false, std::memory_order_release);

    if (still_needs_overlay) {
      unfreeze_overlay(state);
      if (session.mode == OverlayMode::MoveWindow) {
        modes::move_window::on_transform_finished(state);
      } else {
        worker::request_focus_sync(state);
      }
    } else {
      stop_overlay(state);
    }
  }

  // 叠加层已停止（含变换前已按三步时序停掉的虚拟屏会话）：游戏窗口已离开虚拟屏，安全恢复虚拟屏模式。
  if (!is_running(state)) {
    restore_virtual_display_if_needed(state);
  }
}

auto prepare_window_reset(core::AppState& state, const utils::display::MonitorInfo& viewing_monitor,
                          int target_width, int target_height) -> void {
  if (!is_running(state)) {
    return;
  }

  const int screen_w = utils::display::rect_width(viewing_monitor.monitor_rect);
  const int screen_h = utils::display::rect_height(viewing_monitor.monitor_rect);
  if (!geometry::should_use_overlay(target_width, target_height, screen_w, screen_h)) {
    // 先拆离叠加层并归还光标，暂留虚拟屏待游戏窗口迁回展示屏后再恢复分辨率。
    stop_overlay(state, false, false);
  }
}

}  // namespace features::overlay
