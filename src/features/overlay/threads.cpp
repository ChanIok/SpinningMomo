#include "features/overlay/threads.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/interaction.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "features/overlay/window.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::threads {

auto start_threads(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  try {
    // 启动钩子线程
    overlay_state.threads.hook_thread = std::jthread([&state](std::stop_token token) {
      state.overlay->threads.hook_thread_id = GetCurrentThreadId();
      hook_thread_proc(state, token);
    });
    // 启动窗口管理线程
    overlay_state.threads.window_manager_thread = std::jthread([&state](std::stop_token token) {
      state.overlay->threads.window_manager_thread_id = GetCurrentThreadId();
      window_manager_thread_proc(state, token);
    });
    return {};
  } catch (const std::exception& e) {
    return std::unexpected(std::format("Failed to start threads: {}", e.what()));
  }
}

auto stop_threads(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  // 请求停止线程并发送 WM_QUIT 消息
  if (overlay_state.threads.hook_thread.joinable() && overlay_state.threads.hook_thread_id != 0) {
    overlay_state.threads.hook_thread.request_stop();
    PostThreadMessage(overlay_state.threads.hook_thread_id, WM_QUIT, 0, 0);
  }
  if (overlay_state.threads.window_manager_thread.joinable() &&
      overlay_state.threads.window_manager_thread_id != 0) {
    overlay_state.threads.window_manager_thread.request_stop();
    PostThreadMessage(overlay_state.threads.window_manager_thread_id, WM_QUIT, 0, 0);
  }
}

auto wait_for_threads(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.threads.hook_thread.joinable()) {
    Logger().debug("Waiting for hook thread to join");
    overlay_state.threads.hook_thread.join();
  }
  if (overlay_state.threads.window_manager_thread.joinable()) {
    Logger().debug("Waiting for window manager thread to join");
    overlay_state.threads.window_manager_thread.join();
  }
}

auto hook_thread_proc(core::AppState& state, std::stop_token token) -> void {
  // 初始化交互系统
  if (auto result = interaction::initialize_interaction(state); !result) {
    return;
  }

  if (auto result = interaction::install_window_event_hook(state); !result) {
    interaction::uninstall_hooks(state);
    return;
  }

  // 消息循环
  MSG msg;
  while (!token.stop_requested()) {
    DWORD result = GetMessage(&msg, nullptr, 0, 0);
    if (result == -1 || result == 0) {
      break;
    }

    TranslateMessage(&msg);
    DispatchMessage(&msg);
  }

  // 清理钩子
  interaction::uninstall_hooks(state);
}

auto window_manager_thread_proc(core::AppState& state, std::stop_token token) -> void {
  auto& overlay_state = *state.overlay;

  // 创建定时器窗口
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(WNDCLASSEXW);
  wc.lpfnWndProc = DefWindowProc;
  wc.hInstance = GetModuleHandle(nullptr);
  wc.lpszClassName = L"WindowManagerClass";

  if (!RegisterClassExW(&wc)) {
    return;
  }

  HWND timer_window = CreateWindowExW(0, L"WindowManagerClass", L"Timer Window", 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, GetModuleHandle(nullptr), nullptr);

  if (!timer_window) {
    UnregisterClassW(L"WindowManagerClass", GetModuleHandle(nullptr));
    return;
  }

  overlay_state.window.timer_window = timer_window;

  // 设置定时器：单屏移窗模式 ~60Hz；虚拟屏模式仅做轻量坐标路由 ~120Hz。
  const UINT timer_interval_ms = overlay_state.mode == OverlayMode::VirtualDisplay ? 8u : 16u;
  SetTimer(timer_window, 1, timer_interval_ms, nullptr);

  bool raw_mouse_registered = false;
  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    // 注册被动只读鼠标原始输入，用于在游戏窗口紧贴虚拟屏物理边缘时感知继续向外推的意图。
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;  // HID_USAGE_PAGE_GENERIC
    rid.usUsage = 0x02;      // HID_USAGE_GENERIC_MOUSE
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = timer_window;
    raw_mouse_registered = (RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE);
    if (!raw_mouse_registered) {
      Logger().warn("Failed to register raw mouse input for virtual display edge crossing: {}",
                    GetLastError());
    }
  }

  // 消息循环
  MSG msg;
  while (!token.stop_requested()) {
    BOOL result = GetMessage(&msg, nullptr, 0, 0);
    if (result == -1 || result == 0) {
      break;
    }

    switch (msg.message) {
      case WM_TIMER:
        if (overlay_state.mode == OverlayMode::VirtualDisplay) {
          interaction::update_virtual_display_cursor(state);
        } else {
          interaction::update_game_window_position(state);
        }
        break;

      case WM_INPUT:
        if (overlay_state.mode == OverlayMode::VirtualDisplay) {
          interaction::handle_raw_mouse_input(state, reinterpret_cast<HRAWINPUT>(msg.lParam));
        }
        break;

      case WM_WINDOW_EVENT: {
        // 处理窗口事件
        DWORD event = static_cast<DWORD>(msg.wParam);
        HWND hwnd = reinterpret_cast<HWND>(msg.lParam);
        interaction::handle_window_event(state, event, hwnd);
        break;
      }

      case WM_FLOATING_WINDOW_SHOWN:
        interaction::handle_floating_window_shown(state);
        break;
    }

    TranslateMessage(&msg);
    DispatchMessage(&msg);
  }

  // 清理资源
  if (raw_mouse_registered) {
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.dwFlags = RIDEV_REMOVE;
    rid.hwndTarget = nullptr;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
  }
  KillTimer(timer_window, 1);
  DestroyWindow(timer_window);
  UnregisterClassW(L"WindowManagerClass", GetModuleHandle(nullptr));
  overlay_state.window.timer_window = nullptr;
}

}  // namespace features::overlay::threads
