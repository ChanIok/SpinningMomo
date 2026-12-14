#include "core/commands/registry.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/commands/state.hpp"
#include "core/commands/types.hpp"
#include "core/i18n/state.hpp"
#include "core/i18n/types.hpp"
#include "core/notifications/notifications.hpp"
#include "core/state/app_state.hpp"
#include "features/settings/state.hpp"
#include "utils/logger/logger.hpp"

namespace core::commands {

static core::commands::CommandState* g_mouse_hotkey_state = nullptr;

// 这个钩子故意不消费任何按键消息，只保留一个最小的全局键盘挂载。
LRESULT CALLBACK keyboard_keepalive_proc(int code, WPARAM wParam, LPARAM lParam) {
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

auto install_keyboard_keepalive_hook(core::AppState& state) -> void {
  auto& cmd_state = *state.commands;
  if (cmd_state.keyboard_keepalive_hook) {
    return;
  }

  // 独立于 RegisterHotKey/设置刷新生命周期，避免热键重载时反复装卸这个常驻钩子。
  auto hook =
      SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_keepalive_proc, GetModuleHandleW(nullptr), 0);
  if (!hook) {
    auto error = GetLastError();
    Logger().warn("Failed to install keyboard keepalive hook, error code: {}", error);
    return;
  }

  cmd_state.keyboard_keepalive_hook = hook;
  Logger().info("Keyboard keepalive hook installed");
}

auto uninstall_keyboard_keepalive_hook(core::AppState& state) -> void {
  auto& cmd_state = *state.commands;
  if (!cmd_state.keyboard_keepalive_hook) {
    return;
  }

  UnhookWindowsHookEx(cmd_state.keyboard_keepalive_hook);
  cmd_state.keyboard_keepalive_hook = nullptr;
  Logger().info("Keyboard keepalive hook uninstalled");
}

auto is_mouse_side_key(UINT key) -> bool { return key == VK_XBUTTON1 || key == VK_XBUTTON2; }

auto make_mouse_combo(UINT modifiers, UINT key) -> std::uint32_t {
  constexpr UINT kSupportedModifiers = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
  auto masked_modifiers = modifiers & kSupportedModifiers;
  return (static_cast<std::uint32_t>(masked_modifiers & 0xFFFFu) << 16u) |
         static_cast<std::uint32_t>(key & 0xFFFFu);
}

auto get_current_hotkey_modifiers() -> UINT {
  UINT modifiers = 0;
  if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) {
    modifiers |= MOD_ALT;
  }
  if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
    modifiers |= MOD_CONTROL;
  }
  if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
    modifiers |= MOD_SHIFT;
  }
  if ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0) {
    modifiers |= MOD_WIN;
  }
  return modifiers;
}

LRESULT CALLBACK mouse_hotkey_proc(int code, WPARAM wParam, LPARAM lParam) {
  if (code == HC_ACTION && g_mouse_hotkey_state && wParam == WM_XBUTTONDOWN) {
    auto* mouse_info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
    if (mouse_info) {
      UINT key = 0;
      auto button = HIWORD(mouse_info->mouseData);
      if (button == XBUTTON1) {
        key = VK_XBUTTON1;
      } else if (button == XBUTTON2) {
        key = VK_XBUTTON2;
      }

      if (key != 0) {
        auto combo = make_mouse_combo(get_current_hotkey_modifiers(), key);
        auto it = g_mouse_hotkey_state->mouse_combo_to_hotkey_id.find(combo);
        if (it != g_mouse_hotkey_state->mouse_combo_to_hotkey_id.end()) {
          auto target_hwnd = g_mouse_hotkey_state->mouse_hotkey_target_hwnd;
          if (target_hwnd && IsWindow(target_hwnd)) {
            PostMessageW(target_hwnd, WM_HOTKEY, static_cast<WPARAM>(it->second), 0);
          }
        }
      }
    }
  }

  return CallNextHookEx(nullptr, code, wParam, lParam);
}

auto install_mouse_hotkey_hook(core::commands::CommandState& cmd_state, HWND hwnd) -> bool {
  if (cmd_state.mouse_hotkey_hook) {
    cmd_state.mouse_hotkey_target_hwnd = hwnd;
    g_mouse_hotkey_state = &cmd_state;
    return true;
  }

  auto hook = SetWindowsHookExW(WH_MOUSE_LL, mouse_hotkey_proc, GetModuleHandleW(nullptr), 0);
  if (!hook) {
    auto error = GetLastError();
    Logger().error("Failed to install mouse hotkey hook, error code: {}", error);
    return false;
  }

  cmd_state.mouse_hotkey_hook = hook;
  cmd_state.mouse_hotkey_target_hwnd = hwnd;
  g_mouse_hotkey_state = &cmd_state;
  Logger().info("Mouse hotkey hook installed");
  return true;
}

auto uninstall_mouse_hotkey_hook(core::commands::CommandState& cmd_state) -> void {
  if (cmd_state.mouse_hotkey_hook) {
    UnhookWindowsHookEx(cmd_state.mouse_hotkey_hook);
    cmd_state.mouse_hotkey_hook = nullptr;
    Logger().info("Mouse hotkey hook uninstalled");
  }

  cmd_state.mouse_hotkey_target_hwnd = nullptr;
  cmd_state.mouse_combo_to_hotkey_id.clear();
  if (g_mouse_hotkey_state == &cmd_state) {
    g_mouse_hotkey_state = nullptr;
  }
}

// 按 ID 调用注册命令；失败原因原样返回，由调用方决定如何呈现
auto invoke_command(core::AppState& state, const std::string& id)
    -> std::expected<void, std::string> {
  auto& registry = state.commands->registry;
  auto it = registry.descriptors.find(id);
  if (it == registry.descriptors.end()) {
    return std::unexpected("command not registered");
  }

  if (!it->second.action) {
    return std::unexpected("command has no action");
  }

  try {
    it->second.action();
    Logger().debug("Invoked command: {}", id);
    return {};
  } catch (const std::exception& e) {
    return std::unexpected(e.what());
  }
}

// 记录失败原因，并用命令自身的 i18n 名称告诉用户是哪一步失败了
auto report_command_failure(core::AppState& state, const std::string& id, const std::string& reason)
    -> void {
  Logger().error("Failed to invoke command {}: {}", id, reason);

  const auto& texts = state.i18n->texts;
  std::string message = core::i18n::get_text(texts, "message.command_failed");
  if (const auto* descriptor = get_command(state, id)) {
    message += ": " + core::i18n::get_text(texts, descriptor->i18n_key);
  } else {
    message += ": " + id;
  }
  message += " (" + reason + ")";

  core::notifications::show_notification(state, core::i18n::get_text(texts, "label.app_name"),
                                         message);
}

// 获取注册表中的命令描述符只读视图，不复制内部回调
auto get_command(const core::AppState& state, const std::string& id) -> const CommandDescriptor* {
  const auto& registry = state.commands->registry;
  auto it = registry.descriptors.find(id);
  if (it == registry.descriptors.end()) {
    return nullptr;
  }
  return &it->second;
}

// 按注册顺序生成命令元数据快照，不复制注册表持有的行为
auto get_all_commands(const core::AppState& state) -> std::vector<CommandDescriptorData> {
  const auto& registry = state.commands->registry;
  std::vector<CommandDescriptorData> result;
  result.reserve(registry.registration_order.size());

  // 只导出前端需要的稳定字段，action 和 get_state 始终留在注册表中
  for (const auto& id : registry.registration_order) {
    auto it = registry.descriptors.find(id);
    if (it != registry.descriptors.end()) {
      result.push_back(CommandDescriptorData{
          .id = it->second.id,
          .i18n_key = it->second.i18n_key,
          .is_toggle = it->second.is_toggle,
      });
    }
  }

  return result;
}

// 查询 toggle 命令的实时状态，无状态读取器或普通命令统一返回 false
auto is_toggle_on(const core::AppState& state, const std::string& id) -> bool {
  const auto& registry = state.commands->registry;
  auto it = registry.descriptors.find(id);
  if (it == registry.descriptors.end()) {
    return false;
  }
  const auto& command = it->second;
  if (!command.is_toggle || !command.get_state) {
    return false;
  }
  return command.get_state();
}

// 从 settings 获取热键配置（根据 settings_path）
auto get_hotkey_from_settings(const core::AppState& state, const HotkeyBinding& binding)
    -> std::pair<UINT, UINT> {
  const auto& settings = state.settings->raw;

  if (binding.settings_path == "app.hotkey.floating_window") {
    auto result = std::pair{settings.app.hotkey.floating_window.modifiers,
                            settings.app.hotkey.floating_window.key};
    Logger().debug("Hotkey config for '{}': modifiers={}, key={}", binding.settings_path,
                   result.first, result.second);
    return result;
  } else if (binding.settings_path == "app.hotkey.screenshot") {
    auto result =
        std::pair{settings.app.hotkey.screenshot.modifiers, settings.app.hotkey.screenshot.key};
    Logger().debug("Hotkey config for '{}': modifiers={}, key={}", binding.settings_path,
                   result.first, result.second);
    return result;
  } else if (binding.settings_path == "app.hotkey.composition_guides") {
    const auto& guides = settings.app.hotkey.composition_guides;
    return std::pair{guides.modifiers, guides.key};
  } else if (binding.settings_path == "app.hotkey.recording") {
    auto result =
        std::pair{settings.app.hotkey.recording.modifiers, settings.app.hotkey.recording.key};
    Logger().debug("Hotkey config for '{}': modifiers={}, key={}", binding.settings_path,
                   result.first, result.second);
    return result;
  }

  // 如果没有配置，使用默认值
  Logger().debug("Using default hotkey for '{}': modifiers={}, key={}", binding.settings_path,
                 binding.modifiers, binding.key);
  return {binding.modifiers, binding.key};
}

auto register_all_hotkeys(core::AppState& state, HWND hwnd) -> void {
  Logger().info("=== Starting hotkey registration ===");

  if (!hwnd) {
    Logger().error("Cannot register hotkeys: HWND is null");
    return;
  }

  Logger().debug("HWND for hotkey registration: {}", reinterpret_cast<void*>(hwnd));

  auto& cmd_state = *state.commands;

  uninstall_mouse_hotkey_hook(cmd_state);
  cmd_state.hotkey_to_command.clear();
  cmd_state.next_hotkey_id = 1;

  Logger().info("Total commands in registry: {}", cmd_state.registry.descriptors.size());

  for (const auto& [id, descriptor] : cmd_state.registry.descriptors) {
    if (!descriptor.hotkey) {
      continue;
    }

    const auto& binding = *descriptor.hotkey;
    Logger().debug("Processing hotkey for command '{}', settings_path='{}'", id,
                   binding.settings_path);

    auto [modifiers, key] = get_hotkey_from_settings(state, binding);

    if (key == 0) {
      Logger().debug("No hotkey assigned to command '{}'", id);
      continue;
    }

    int hotkey_id = cmd_state.next_hotkey_id++;

    if (is_mouse_side_key(key)) {
      auto combo = make_mouse_combo(modifiers, key);
      if (cmd_state.mouse_combo_to_hotkey_id.contains(combo)) {
        Logger().error("Duplicate mouse hotkey for command '{}' (modifiers={}, key={}), skipping",
                       id, modifiers & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN), key);
        continue;
      }

      cmd_state.hotkey_to_command[hotkey_id] = id;
      cmd_state.mouse_combo_to_hotkey_id[combo] = hotkey_id;

      Logger().info("Registered mouse hotkey {} for command '{}' (modifiers={}, key={})", hotkey_id,
                    id, modifiers & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN), key);
      continue;
    }

    // 仅显式允许的热键响应键盘长按连发，避免开关操作被重复执行。
    const UINT registration_modifiers =
        binding.allow_repeat ? modifiers : (modifiers | MOD_NOREPEAT);
    if (::RegisterHotKey(hwnd, hotkey_id, registration_modifiers, key)) {
      cmd_state.hotkey_to_command[hotkey_id] = id;
      Logger().info("Successfully registered hotkey {} for command '{}' (modifiers={}, key={})",
                    hotkey_id, id, modifiers, key);
      continue;
    }

    DWORD error = ::GetLastError();
    Logger().error(
        "Failed to register hotkey for command '{}' (modifiers={}, key={}), error code: {}", id,
        modifiers, key, error);
  }

  if (!cmd_state.mouse_combo_to_hotkey_id.empty() && !install_mouse_hotkey_hook(cmd_state, hwnd)) {
    for (const auto& [_, mouse_hotkey_id] : cmd_state.mouse_combo_to_hotkey_id) {
      cmd_state.hotkey_to_command.erase(mouse_hotkey_id);
    }
    cmd_state.mouse_combo_to_hotkey_id.clear();
    Logger().error("Mouse side-button hotkeys disabled because hook installation failed");
  }

  Logger().info("=== Hotkey registration complete: {} hotkeys registered ===",
                cmd_state.hotkey_to_command.size());
}

auto unregister_all_hotkeys(core::AppState& state, HWND hwnd) -> void {
  auto& cmd_state = *state.commands;

  uninstall_mouse_hotkey_hook(cmd_state);

  if (hwnd) {
    for (const auto& [hotkey_id, _] : cmd_state.hotkey_to_command) {
      ::UnregisterHotKey(hwnd, hotkey_id);
    }
  }

  Logger().info("Unregistered {} hotkeys", cmd_state.hotkey_to_command.size());
  cmd_state.hotkey_to_command.clear();
  cmd_state.next_hotkey_id = 1;
}

auto handle_hotkey(core::AppState& state, int hotkey_id) -> std::optional<std::string> {
  Logger().debug("Received hotkey event, hotkey_id={}", hotkey_id);

  auto& cmd_state = *state.commands;
  auto it = cmd_state.hotkey_to_command.find(hotkey_id);
  if (it != cmd_state.hotkey_to_command.end()) {
    const auto& command_id = it->second;
    Logger().info("Hotkey {} mapped to command '{}', invoking...", hotkey_id, command_id);
    if (auto result = invoke_command(state, command_id); !result) {
      report_command_failure(state, command_id, result.error());
    }
    return command_id;
  }

  Logger().warn("Hotkey {} not found in hotkey_to_command map (map size: {})", hotkey_id,
                cmd_state.hotkey_to_command.size());
  return std::nullopt;
}

}  // namespace core::commands
