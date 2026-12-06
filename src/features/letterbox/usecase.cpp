#include "features/letterbox/usecase.hpp"

#include "vendor/std.hpp"

#include "core/i18n/state.hpp"
#include "core/notifications/notifications.hpp"
#include "core/state/app_state.hpp"
#include "features/adb_mode/device_session.hpp"
#include "features/letterbox/letterbox.hpp"
#include "features/letterbox/state.hpp"
#include "features/overlay/overlay.hpp"
#include "features/settings/settings.hpp"
#include "features/settings/state.hpp"
#include "features/window_control/window_control.hpp"
#include "utils/logger/logger.hpp"
#include "utils/string/string.hpp"

namespace features::letterbox {

// 切换黑边模式
auto toggle_letterbox(core::AppState& state) -> void {
  bool is_enabled = state.letterbox->enabled;

  if (!is_enabled && features::adb_mode::session::is_connected(state)) {
    core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                           state.i18n->texts["message.adb_feature_unavailable"]);
    return;
  }

  std::wstring window_title = utils::string::FromUtf8(state.settings->raw.window.target_title);
  auto target_window = features::window_control::find_target_window(window_title);
  const bool overlay_running = features::overlay::is_running(state);
  std::optional<utils::display::MonitorInfo> monitor_info;
  if (target_window && !is_enabled && !overlay_running) {
    auto resolved = features::window_control::resolve_working_monitor(state);
    if (!resolved) {
      core::notifications::show_notification(
          state, state.i18n->texts["label.app_name"],
          state.i18n->texts["message.letterbox_toggle_failed"] + resolved.error());
      return;
    }
    monitor_info = *resolved;
  }

  auto old_settings = state.settings->raw;

  // 切换启用状态（若叠加层正在运行，set_letterbox_mode 会原地刷新叠加层布局与画面）
  state.letterbox->enabled = !is_enabled;
  features::overlay::set_letterbox_mode(state, !is_enabled);

  // 同步到 settings 并持久化
  state.settings->raw.features.letterbox.enabled = !is_enabled;

  // 保存设置到文件
  bool did_persist_settings = false;
  auto settings_path = features::settings::get_settings_path();
  if (settings_path) {
    auto save_result =
        features::settings::save_settings_to_file(settings_path.value(), state.settings->raw);
    if (!save_result) {
      Logger().error("Failed to save settings: {}", save_result.error());
    } else {
      did_persist_settings = true;
    }
  } else {
    Logger().error("Failed to get settings path: {}", settings_path.error());
  }

  if (did_persist_settings) {
    features::settings::notify_settings_changed(state, old_settings,
                                                "Settings updated via letterbox toggle");
  }

  // 叠加层正在运行时由叠加层原地接管黑边；关闭黑边时额外确保独立黑边窗也已彻底关闭。
  if (overlay_running) {
    if (is_enabled) {
      if (auto result = features::letterbox::shutdown(state); !result) {
        Logger().error("Failed to shutdown letterbox: {}", result.error());
      }
    }
    return;
  }

  // 叠加层未运行时，由独立黑边窗口模块处理
  if (!is_enabled) {
    if (target_window) {
      if (auto result = features::letterbox::show(state, *target_window, *monitor_info); !result) {
        Logger().error("Failed to show letterbox: {}", result.error());
        // 回滚启用状态
        state.letterbox->enabled = false;
        state.settings->raw.features.letterbox.enabled = false;
        std::string error_message =
            state.i18n->texts["message.letterbox_toggle_failed"] + result.error();
        core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                               error_message);
      }
    }
  } else {
    if (auto result = features::letterbox::shutdown(state); !result) {
      Logger().error("Failed to shutdown letterbox: {}", result.error());
      std::string error_message =
          state.i18n->texts["message.letterbox_toggle_failed"] + result.error();
      core::notifications::show_notification(state, state.i18n->texts["label.app_name"],
                                             error_message);
    }
  }
}

}  // namespace features::letterbox
