#include "features/overlay/usecase.hpp"

#include "vendor/std.hpp"

#include "core/i18n/state.hpp"
#include "core/notifications/notifications.hpp"
#include "core/state/app_state.hpp"
#include "features/adb_mode/device_session.hpp"
#include "features/letterbox/letterbox.hpp"
#include "features/letterbox/state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/overlay.hpp"
#include "features/overlay/state.hpp"
#include "features/preview/preview.hpp"
#include "features/preview/state.hpp"
#include "features/settings/state.hpp"
#include "features/window_control/types.hpp"
#include "features/window_control/window_control.hpp"
#include "utils/display/display.hpp"
#include "utils/logger/logger.hpp"
#include "utils/string/string.hpp"

namespace features::overlay {

// 切换叠加层功能
auto toggle_overlay(core::AppState& state) -> void {
  bool is_enabled = state.overlay->enabled;

  if (!is_enabled && features::adb_mode::session::is_connected(state)) {
    core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                           state.i18n->texts["message.adb_feature_unavailable"]);
    return;
  }

  if (!is_enabled) {
    std::wstring window_title = utils::string::FromUtf8(state.settings->raw.window.target_title);
    auto target_window = features::window_control::find_target_window(window_title);
    if (!target_window) {
      core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                             state.i18n->texts["message.window_not_found"]);
      return;
    }
    auto monitor_info = features::window_control::resolve_working_monitor(state);
    if (!monitor_info) {
      core::notifications::show_notification(
          state, state.i18n->texts["label.app_name"],
          state.i18n->texts["message.overlay_start_failed"] + monitor_info.error());
      return;
    }
    state.overlay->enabled = true;

    // 用户想启用叠加层
    // 预览窗与叠加层互斥，若预览窗运行则先关闭
    if (state.preview && state.preview->running.load(std::memory_order_acquire)) {
      features::preview::stop_preview(state);
      core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                             state.i18n->texts["message.preview_overlay_conflict"]);
    }
    // 如果启用了黑边模式，关闭黑边窗口
    if (state.letterbox->enabled) {
      if (auto result = features::letterbox::shutdown(state); !result) {
        Logger().error("Failed to shutdown letterbox: {}", result.error());
      }
    }

    // 虚拟屏模式下，若游戏当前已超过展示屏，先把虚拟屏调整到合适模式并迁入游戏窗口。
    bool moved_to_virtual_display = false;
    if (features::overlay::is_virtual_display_mode_enabled(state)) {
      auto dimensions = features::overlay::geometry::get_window_dimensions(*target_window);
      const int screen_w = utils::display::rect_width(monitor_info->monitor_rect);
      const int screen_h = utils::display::rect_height(monitor_info->monitor_rect);
      if (dimensions && features::overlay::geometry::should_use_overlay(
                            dimensions->first, dimensions->second, screen_w, screen_h)) {
        auto virtual_monitor = features::overlay::prepare_virtual_display_for_size(
            state, *monitor_info, dimensions->first, dimensions->second);
        if (!virtual_monitor) {
          Logger().error("Failed to prepare virtual display for overlay: {}",
                         virtual_monitor.error());
          state.overlay->enabled = false;
          core::notifications::show_notification(
              state, state.i18n->texts["label.app_name"],
              state.i18n->texts["message.overlay_start_failed"] + virtual_monitor.error());
          return;
        }

        features::window_control::Resolution current_res{
            .width = dimensions->first,
            .height = dimensions->second,
        };
        features::window_control::TransformOptions move_options{
            .activate_window = false,
            .force_borderless = true,
        };
        if (auto move_result = features::window_control::apply_window_transform(
                state, *target_window, current_res, *virtual_monitor, move_options);
            !move_result) {
          Logger().error("Failed to move target window to virtual display: {}",
                         move_result.error());
          features::overlay::restore_virtual_display_if_needed(state);
          state.overlay->enabled = false;
          core::notifications::show_notification(
              state, state.i18n->texts["label.app_name"],
              state.i18n->texts["message.overlay_start_failed"] + move_result.error());
          return;
        }
        moved_to_virtual_display = true;
      }
    }

    if (auto result = features::overlay::start_overlay(state, *target_window, *monitor_info);
        !result) {
      Logger().error("Failed to start overlay: {}", result.error());
      if (moved_to_virtual_display) {
        if (auto dimensions = features::overlay::geometry::get_window_dimensions(*target_window)) {
          [[maybe_unused]] auto move_back = features::window_control::apply_window_transform(
              state, *target_window, {dimensions->first, dimensions->second}, *monitor_info,
              {.activate_window = false});
        }
        features::overlay::restore_virtual_display_if_needed(state);
      }
      state.overlay->enabled = false;
      core::notifications::show_notification(
          state, state.i18n->texts["label.app_name"],
          state.i18n->texts["message.overlay_start_failed"] + result.error());
    }
  } else {
    // 停止不依赖当前屏幕设置，显示器断开后仍可关闭叠加层。
    state.overlay->enabled = false;
    features::overlay::stop_overlay(state);

    // 如果启用了黑边模式，重新显示黑边窗口
    if (state.letterbox->enabled) {
      std::wstring window_title = utils::string::FromUtf8(state.settings->raw.window.target_title);
      auto target_window = features::window_control::find_target_window(window_title);
      if (target_window) {
        auto monitor_info = features::window_control::resolve_working_monitor(state);
        if (!monitor_info) {
          core::notifications::show_notification(
              state, state.i18n->texts["label.app_name"],
              state.i18n->texts["message.overlay_start_failed"] + monitor_info.error());
          return;
        }
        if (auto result = features::letterbox::show(state, *target_window, *monitor_info);
            !result) {
          Logger().error("Failed to show letterbox: {}", result.error());
        }
      }
    }
  }
}

}  // namespace features::overlay
