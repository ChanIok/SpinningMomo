#pragma once

#include "vendor/std.hpp"

// Auto-generated embedded English locale header
// DO NOT EDIT - This file contains embedded locale data
//
// Source: src/locales/en-US.json
// Variable: en_us_json

namespace embedded_locales {

// Embedded English JSON content as string_view
// Size: 6524 bytes
constexpr std::string_view en_us_json = R"EmbeddedJson({
  "version": "1.0",

  "menu.app_main": "Main UI",
  "menu.app_float": "Floating Window",
  "menu.app_exit": "Exit",
  "menu.app_user_guide": "User Guide",
  "menu.float_show": "Show Floating Window",
  "menu.float_hide": "Hide Floating Window",
  "menu.float_toggle": "Show/Hide Floating Window",

  "menu.window_select": "Select Window",
  "menu.window_no_available": "(No Available Windows)",
  "menu.window_ratio": "Window Ratio",
  "menu.window_resolution": "Resolution",
  "menu.window_reset": "Reset",
  "menu.window_toggle_borderless": "Toggle Window Border",

  "menu.screenshot_capture": "Capture",
  "menu.output_open_folder": "Output Folder",
  "menu.external_album_open_folder": "Game Album",
  "menu.overlay_toggle": "Overlay",
  "menu.photography_toggle": "Advanced Photography",
  "menu.preview_toggle": "Preview",
  "menu.recording_toggle": "Record",
  "menu.composition_guides_toggle": "Composition guides",
  "menu.letterbox_toggle": "Letterbox",
  "menu.adb_mode": "ADB Mode",


  "menu.settings_config": "Open Config",
  "menu.settings_language": "Language",

  "message.app_startup": "Window ratio adjustment tool is running in background.\nPress [",
  "message.app_startup_suffix": "] to show/hide the adjustment window",
  "message.app_feature_not_supported": "This feature requires Windows 10 1803 or higher and has been disabled.",

  "message.window_selected": "Window Selected",
  "message.window_adjust_success": "Window adjusted successfully!",
  "message.window_adjust_failed": "Failed to adjust window. May need administrator privileges, or window doesn't support resizing.",
  "message.window_not_found": "Target window not found. Please ensure the window is running.",
  "message.window_reset_success": "Window has been reset to screen size.",
  "message.window_reset_failed": "Failed to reset window size.",
  "message.adb_connect_success": "ADB device connected.",
  "message.adb_connect_failed": "Failed to connect ADB device",
  "message.adb_disconnect_success": "ADB device disconnected.",
  "message.adb_disconnect_failed": "Failed to disconnect ADB device",
  "message.adb_operation_failed": "ADB device operation failed",
  "message.adb_not_connected": "ADB device is not connected",
  "message.adb_feature_unavailable": "This feature is unavailable in ADB mode.",
  "message.adb_no_emulator_found": "No running emulator was found. Please start your emulator first.",
  "message.adb_multiple_emulators_found": "Multiple emulators found. Please specify device in settings.",
  "message.adb_custom_path_empty": "Custom ADB path is enabled, but no executable was selected.",
  "adb.error.recording_already_in_progress": "Recording is already in progress",
  "adb.error.version_too_low": "Internal audio capture requires Android {required} (API 33) or higher, current version: {current}",
  "adb.error.get_display_size_failed": "Failed to get display dimensions: {message}",
  "adb.error.encoder_not_found": "Device has no {codec} video encoder",
  "adb.error.encoder_not_supported": "Current resolution {width}x{height} cannot start on {codec} encoder ({driver}): {message}. Please adjust resolution or switch codec",
  "adb.error.bind_stream_socket_failed": "Failed to bind recording stream socket: {message}",
  "adb.error.start_recording_failed": "Failed to start recording: {message}",

  "message.command_failed": "Action failed",
  "message.screenshot_success": "Screenshot saved: ",
  "message.screenshot_failed": "Screenshot failed",
  "message.screenshot_jpeg_failed": "Failed to save JPEG",
  "message.screenshot_jxr_success": "JXR saved: ",
  "message.screenshot_jxr_failed": "Failed to save JXR",
  "message.preview_overlay_conflict": "Preview Window and Overlay Window cannot be used simultaneously, and one of the functions has been automatically disabled.",
  "message.preview_start_failed": "Failed to start preview window: ",
  "message.preview_failed": "Preview window stopped due to an error: ",
  "message.overlay_start_failed": "Failed to start overlay window: ",
  "message.letterbox_toggle_failed": "Failed to toggle letterbox mode: ",
  "message.photography_start_failed": "Failed to start advanced photography: ",
  "message.recording_started": "Recording started.",
  "message.recording_saved": "Recording saved: ",
  "message.recording_start_failed": "Failed to start recording: ",
  "message.recording_failed": "Recording failed: ",
  "message.recording_stopping": "Recording is stopping and finalizing. Please wait.",
  "message.recording_overload": "Encoder overloaded. Reduce the resolution or frame rate.",
  "message.recording_write_backlog": "Recording data is waiting to be written. Recording may fail if the backlog continues. Check the write speed of the save location or lower the recording bitrate.",
  "message.recording_stop_failed": "Failed to stop recording: ",
  "message.gallery_folder_sync_failed": "Automatic gallery sync for this folder has been paused. Resolve the problem, then retry.",
  "message.http_server_start_failed": "The local service failed to start. Some features may be unavailable. Check the logs for details.",

  "notification.action.view": "View",
  "notification.action.retry": "Retry",

  "photography.long_exposure_off": "Long Exposure Off",
  "photography.long_exposure_frames": "Long Exposure {} Frames",

  "message.settings_hotkey_prompt": "Please press new hotkey combination...\nSupports Ctrl, Shift, Alt with other keys",
  "message.settings_hotkey_success": "Hotkey set to: ",
  "message.settings_hotkey_failed": "Hotkey setting failed, restored to default.",
  "message.settings_hotkey_register_failed": "Failed to register hotkey. The program can still be used, but the shortcut will not be available.",
  "message.settings_config_help": "Config File Help:\n1. [AspectRatioItems] section for custom ratios\n2. [ResolutionItems] section for custom resolutions\n3. Restart app after saving",
  "message.settings_load_failed": "Failed to load config, please check the config file.",
  "message.settings_format_error": "Format error: ",
  "message.settings_ratio_format_example": "Please use correct format, e.g.: 16:10,17:10",
  "message.settings_resolution_format_example": "Please use correct format, e.g.: 3840x2160,7680x4320",
  "message.update_available_about_prefix": "v{0} is available. Install from the About page.",
  "message.app_updated_to_prefix": "Successfully updated to version ",

  "label.app_name": "SpinningMomo",
  "label.language_zh_cn": "中文",
  "label.language_en_us": "English"
}
)EmbeddedJson";

}  // namespace embedded_locales
