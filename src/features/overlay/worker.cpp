#include "features/overlay/worker.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/modes/move_window.hpp"
#include "features/overlay/modes/virtual_display/cursor_router.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::worker {

namespace {

constexpr wchar_t kWorkerWindowClassName[] = L"OverlayWorkerWindowClass";

// 仅在交互工作线程内有效，替代全局指针，随线程退出自动清空。
thread_local core::AppState* t_worker_app_state = nullptr;

// WINEVENT_OUTOFCONTEXT 回调运行在 worker 线程的消息泵上下文中。
// 这里只做零开销 PostMessage，绝不直接改业务状态，防止在同步消息调用期间发生重入。
void CALLBACK win_event_proc(HWINEVENTHOOK /*hook*/, DWORD event, HWND hwnd, LONG id_object,
                             LONG id_child, DWORD /*event_thread*/, DWORD /*event_time*/) {
  core::AppState* state = t_worker_app_state;
  if (!state || !state->overlay) {
    return;
  }

  auto& overlay_state = *state->overlay;

  if (event == EVENT_SYSTEM_FOREGROUND) {
    if (HWND worker_hwnd =
            overlay_state.session.worker.message_hwnd.load(std::memory_order_acquire)) {
      PostMessageW(worker_hwnd, WM_WORKER_FOREGROUND_EVENT, 0, reinterpret_cast<LPARAM>(hwnd));
    }
    return;
  }

  // 目标游戏窗口被销毁时通知主线程 overlay_hwnd 执行停机。
  if (event == EVENT_OBJECT_DESTROY && hwnd == overlay_state.session.target_window &&
      id_object == OBJID_WINDOW && id_child == CHILDID_SELF && overlay_state.host.overlay_hwnd) {
    PostMessageW(overlay_state.host.overlay_hwnd, WM_TARGET_WINDOW_DESTROYED, 0, 0);
  }
}

auto install_win_event_hooks(core::AppState& state) -> std::expected<void, std::string> {
  auto& session = state.overlay->session;
  auto& worker_state = session.worker;

  if (session.target_window) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(session.target_window, &process_id);
    worker_state.game_process_id = process_id;
  }

  worker_state.foreground_hook =
      SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, win_event_proc, 0,
                      0, WINEVENT_OUTOFCONTEXT);
  if (!worker_state.foreground_hook) {
    DWORD error = GetLastError();
    auto error_msg = std::format("Failed to install foreground event hook. Error: {}", error);
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  }

  // 仅监听目标进程内的窗口销毁事件，避免无关进程的销毁噪声。
  worker_state.target_destroy_hook = SetWinEventHook(
      EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, win_event_proc,
      worker_state.game_process_id, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  if (!worker_state.target_destroy_hook) {
    UnhookWinEvent(worker_state.foreground_hook);
    worker_state.foreground_hook = nullptr;

    DWORD error = GetLastError();
    auto error_msg = std::format("Failed to install target window event hook. Error: {}", error);
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  }

  Logger().info("Overlay window event hooks installed");
  return {};
}

auto uninstall_win_event_hooks(WorkerState& worker_state) -> void {
  if (worker_state.foreground_hook) {
    UnhookWinEvent(worker_state.foreground_hook);
    worker_state.foreground_hook = nullptr;
  }
  if (worker_state.target_destroy_hook) {
    UnhookWinEvent(worker_state.target_destroy_hook);
    worker_state.target_destroy_hook = nullptr;
  }
}

auto worker_thread_proc(core::AppState& state, std::stop_token token) -> void {
  auto& session = state.overlay->session;
  auto& worker_state = session.worker;

  t_worker_app_state = &state;
  auto tls_guard = wil::scope_exit([]() { t_worker_app_state = nullptr; });

  HINSTANCE instance = GetModuleHandleW(nullptr);
  WNDCLASSEXW existing{};
  if (!GetClassInfoExW(instance, kWorkerWindowClassName, &existing)) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = kWorkerWindowClassName;
    if (!RegisterClassExW(&wc)) {
      Logger().error("Failed to register overlay worker window class. Error: {}", GetLastError());
      return;
    }
  }

  HWND worker_hwnd = CreateWindowExW(0, kWorkerWindowClassName, L"Overlay Worker Window", 0, 0, 0,
                                     0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
  if (!worker_hwnd) {
    Logger().error("Failed to create overlay worker window. Error: {}", GetLastError());
    return;
  }

  // CreateWindowExW 已为本线程创建消息队列；在此之后发布的 thread_id 可安全接收
  // PostThreadMessageW。
  worker_state.message_hwnd.store(worker_hwnd, std::memory_order_release);
  worker_state.thread_id.store(GetCurrentThreadId(), std::memory_order_release);

  auto window_guard = wil::scope_exit([&worker_state, worker_hwnd]() {
    worker_state.message_hwnd.store(nullptr, std::memory_order_release);
    worker_state.thread_id.store(0, std::memory_order_release);
    DestroyWindow(worker_hwnd);
  });

  if (token.stop_requested()) {
    return;
  }

  if (auto hook_result = install_win_event_hooks(state); !hook_result) {
    return;
  }
  auto hook_guard = wil::scope_exit([&worker_state]() { uninstall_win_event_hooks(worker_state); });

  // MoveWindow ~60Hz 移窗；VirtualDisplay ~120Hz 光标路由与自绘重绘。
  const bool is_virtual_display = (session.mode == OverlayMode::VirtualDisplay);
  const UINT timer_interval_ms = is_virtual_display ? 8u : 16u;
  SetTimer(worker_hwnd, WORKER_TICK_TIMER_ID, timer_interval_ms, nullptr);
  auto timer_guard =
      wil::scope_exit([worker_hwnd]() { KillTimer(worker_hwnd, WORKER_TICK_TIMER_ID); });

  bool raw_mouse_registered = false;
  if (is_virtual_display) {
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;  // HID_USAGE_PAGE_GENERIC
    rid.usUsage = 0x02;      // HID_USAGE_GENERIC_MOUSE
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = worker_hwnd;
    raw_mouse_registered = (RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE);
    if (!raw_mouse_registered) {
      Logger().warn("Failed to register raw mouse input for virtual display edge crossing: {}",
                    GetLastError());
    }
  }
  auto raw_input_guard = wil::scope_exit([raw_mouse_registered]() {
    if (raw_mouse_registered) {
      RAWINPUTDEVICE rid{};
      rid.usUsagePage = 0x01;
      rid.usUsage = 0x02;
      rid.dwFlags = RIDEV_REMOVE;
      rid.hwndTarget = nullptr;
      RegisterRawInputDevices(&rid, 1, sizeof(rid));
    }
  });

  // 钩子安装时前台窗口可能早已稳定，主动投递一次初始焦点同步。
  PostMessageW(worker_hwnd, WM_WORKER_FOREGROUND_EVENT, 0,
               reinterpret_cast<LPARAM>(GetForegroundWindow()));

  MSG msg{};
  while (!token.stop_requested()) {
    BOOL result = GetMessageW(&msg, nullptr, 0, 0);
    if (result == -1 || result == 0) {
      break;
    }

    switch (msg.message) {
      case WM_TIMER:
        if (is_virtual_display) {
          modes::virtual_display::cursor_router::on_timer_tick(state);
        } else {
          modes::move_window::on_timer_tick(state);
        }
        break;

      case WM_INPUT:
        if (is_virtual_display) {
          modes::virtual_display::cursor_router::on_raw_mouse_input(
              state, reinterpret_cast<HRAWINPUT>(msg.lParam));
        }
        break;

      case WM_WORKER_FOREGROUND_EVENT: {
        HWND fg_hwnd = reinterpret_cast<HWND>(msg.lParam);
        if (is_virtual_display) {
          modes::virtual_display::cursor_router::on_foreground_changed(state, fg_hwnd);
        } else {
          modes::move_window::on_foreground_changed(state, fg_hwnd);
        }
        break;
      }

      case WM_WORKER_FLOATING_WINDOW_SHOWN:
        if (is_virtual_display) {
          modes::virtual_display::cursor_router::on_floating_window_shown(state);
        }
        break;
    }

    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

}  // namespace

auto start_worker(core::AppState& state) -> std::expected<void, std::string> {
  auto& worker_state = state.overlay->session.worker;
  try {
    worker_state.thread = std::jthread(
        [&state](std::stop_token token) { worker_thread_proc(state, std::move(token)); });
    return {};
  } catch (const std::exception& e) {
    return std::unexpected(std::format("Failed to start overlay worker thread: {}", e.what()));
  }
}

auto stop_worker(core::AppState& state) -> void {
  auto& worker_state = state.overlay->session.worker;
  if (!worker_state.thread.joinable()) {
    return;
  }

  worker_state.thread.request_stop();
  if (DWORD tid = worker_state.thread_id.load(std::memory_order_acquire); tid != 0) {
    PostThreadMessageW(tid, WM_QUIT, 0, 0);
  }
}

auto wait_for_worker(core::AppState& state) -> void {
  auto& worker_state = state.overlay->session.worker;
  if (worker_state.thread.joinable()) {
    Logger().debug("Waiting for overlay worker thread to join");
    worker_state.thread.join();
  }
}

auto request_focus_sync(core::AppState& state) -> void {
  if (HWND worker_hwnd = state.overlay->session.worker.message_hwnd.load(std::memory_order_acquire);
      worker_hwnd && IsWindow(worker_hwnd)) {
    PostMessageW(worker_hwnd, WM_WORKER_FOREGROUND_EVENT, 0,
                 reinterpret_cast<LPARAM>(GetForegroundWindow()));
  }
}

auto post_floating_window_shown(core::AppState& state) -> void {
  if (HWND worker_hwnd = state.overlay->session.worker.message_hwnd.load(std::memory_order_acquire);
      worker_hwnd && IsWindow(worker_hwnd)) {
    PostMessageW(worker_hwnd, WM_WORKER_FLOATING_WINDOW_SHOWN, 0, 0);
  }
}

}  // namespace features::overlay::worker
