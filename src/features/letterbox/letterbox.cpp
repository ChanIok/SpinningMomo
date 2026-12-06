#include "features/letterbox/letterbox.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/dwmapi.hpp"

#include "core/state/app_state.hpp"
#include "features/letterbox/state.hpp"
#include "utils/display/display.hpp"
#include "utils/logger/logger.hpp"

namespace features::letterbox {

// 仅在 event_thread 内有效，避免全局状态指针跨线程共享
thread_local core::AppState* t_event_app_state = nullptr;

// 检查是否需要显示letterbox（相对工作显示器判断）
auto needs_letterbox(HWND target_window, const utils::display::MonitorInfo& working_monitor)
    -> bool {
  if (!target_window || !IsWindow(target_window)) {
    return false;
  }

  RECT rect;
  GetClientRect(target_window, &rect);
  int window_width = rect.right - rect.left;
  int window_height = rect.bottom - rect.top;

  int screen_width = utils::display::rect_width(working_monitor.monitor_rect);
  int screen_height = utils::display::rect_height(working_monitor.monitor_rect);

  return ((window_width >= screen_width && window_height < screen_height) ||
          (window_height >= screen_height && window_width < screen_width));
}

// 隐藏
auto hide(core::AppState& state) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (!letterbox.is_initialized) {
    return std::unexpected{"Letterbox not initialized"};
  }

  if (letterbox.window_handle) {
    ShowWindow(letterbox.window_handle, SW_HIDE);
  }

  return {};
}

// 更新位置
auto update_position(core::AppState& state) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (!letterbox.is_initialized) {
    return std::unexpected{"Letterbox not initialized"};
  }

  if (!letterbox.target_window) {
    return std::unexpected{"No target window specified"};
  }

  // 检查目标窗口是否有效
  if (!IsWindow(letterbox.target_window)) {
    auto hide_result = hide(state);
    return std::unexpected{"Target window is no longer valid"};
  }

  if (!letterbox.working_monitor) {
    return std::unexpected{"Letterbox working monitor is not initialized"};
  }

  const auto& screen_rect = letterbox.working_monitor->monitor_rect;
  int screen_width = utils::display::rect_width(screen_rect);
  int screen_height = utils::display::rect_height(screen_rect);

  // 设置letterbox窗口为全屏
  SetWindowPos(letterbox.window_handle, letterbox.target_window, screen_rect.left, screen_rect.top,
               screen_width, screen_height, SWP_NOACTIVATE);

  // 设置计时器处理任务栏置底
  SetTimer(letterbox.window_handle, TIMER_TASKBAR_ZORDER, 10, nullptr);

  return {};
}

// 静态回调函数实现
LRESULT CALLBACK letterbox_wnd_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  core::AppState* state = nullptr;

  // 添加WM_NCCREATE处理逻辑
  if (message == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCT*>(lParam);
    state = reinterpret_cast<core::AppState*>(cs->lpCreateParams);
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  } else {
    state = reinterpret_cast<core::AppState*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  }

  // 添加空状态检查
  if (!state) {
    return DefWindowProc(hwnd, message, wParam, lParam);
  }

  auto& letterbox = *state->letterbox;

  switch (message) {
    case WM_TIMER:
      if (wParam == TIMER_TASKBAR_ZORDER) {
        if (HWND taskbar = FindWindow(TEXT("Shell_TrayWnd"), NULL)) {
          SetWindowPos(taskbar, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        KillTimer(hwnd, TIMER_TASKBAR_ZORDER);
      }
      break;

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
      if (letterbox.target_window && IsWindow(letterbox.target_window)) {
        SetForegroundWindow(letterbox.target_window);
        SetWindowPos(letterbox.window_handle, letterbox.target_window, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetTimer(letterbox.window_handle, TIMER_TASKBAR_ZORDER, 10, nullptr);
      }
      break;
  }

  return DefWindowProc(hwnd, message, wParam, lParam);
}

auto register_window_class(HINSTANCE instance) -> std::expected<void, std::string> {
  WNDCLASSEX wcex = {0};
  wcex.cbSize = sizeof(WNDCLASSEX);
  wcex.style = CS_HREDRAW | CS_VREDRAW;
  wcex.lpfnWndProc = letterbox_wnd_proc;
  wcex.hInstance = instance;
  wcex.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wcex.hbrBackground = CreateSolidBrush(RGB(0, 0, 0));
  wcex.lpszClassName = L"LetterboxWindowClass";

  if (!RegisterClassEx(&wcex)) {
    return std::unexpected{
        std::format("Failed to register letterbox window class, error: {}", GetLastError())};
  }

  return {};
}

auto create_letterbox_window(LetterboxState& letterbox, core::AppState* state)
    -> std::expected<void, std::string> {
  letterbox.window_handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                            L"LetterboxWindowClass", L"Letterbox", WS_POPUP, 0, 0,
                                            0, 0, nullptr, nullptr, letterbox.instance, state);

  if (!letterbox.window_handle) {
    return std::unexpected{
        std::format("Failed to create letterbox window, error: {}", GetLastError())};
  }

  SetLayeredWindowAttributes(letterbox.window_handle, 0, 255, LWA_ALPHA);

  return {};
}

// 初始化
auto initialize(core::AppState& state, HINSTANCE instance) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (letterbox.is_initialized) {
    return std::unexpected{"Letterbox already initialized"};
  }

  letterbox.instance = instance;

  // 注册窗口类
  if (auto result = register_window_class(instance); !result) {
    return result;
  }

  // 创建letterbox窗口
  if (auto result = create_letterbox_window(letterbox, &state); !result) {
    return result;
  }

  letterbox.is_initialized = true;
  return {};
}

// 恢复显示与事件监听回调相互依赖，保留这一处前向声明。
auto start_event_monitoring(core::AppState& state, const LetterboxConfig& config)
    -> std::expected<void, std::string>;

// 前后台切换恢复当前会话，不重新选择目标窗口或屏幕。
auto restore_visibility(core::AppState& state) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;
  if (!letterbox.is_initialized) {
    return std::unexpected{"Letterbox not initialized"};
  }

  if (!letterbox.target_window) {
    return std::unexpected{"No target window specified"};
  }

  // 检查目标窗口是否可见
  if (!IsWindowVisible(letterbox.target_window)) {
    return std::unexpected{"Target window is not visible"};
  }

  if (!letterbox.working_monitor) {
    return std::unexpected{"Letterbox working monitor is not initialized"};
  }

  // 检查是否真正需要显示letterbox
  if (!needs_letterbox(letterbox.target_window, *letterbox.working_monitor)) {
    [[maybe_unused]] auto result = hide(state);
    return {};
  }

  // 确保事件监听线程已启动
  if (!state.letterbox->event_thread.joinable()) {
    if (auto result = start_event_monitoring(state, LetterboxConfig{}); !result) {
      return std::unexpected{"Failed to start event monitoring: " + result.error()};
    }
  }

  ShowWindow(letterbox.window_handle, SW_SHOWNA);

  if (auto result = update_position(state); !result) {
    return result;
  }

  return {};
}

LRESULT CALLBACK message_wnd_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  core::AppState* state = nullptr;

  // 添加WM_NCCREATE处理逻辑
  if (message == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<CREATESTRUCT*>(lParam);
    state = reinterpret_cast<core::AppState*>(cs->lpCreateParams);
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  } else {
    state = reinterpret_cast<core::AppState*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  }

  // 添加空状态检查
  if (!state) {
    return DefWindowProc(hwnd, message, wParam, lParam);
  }

  switch (message) {
    case WM_TARGET_WINDOW_FOREGROUND: {
      if (!IsWindowVisible(state->letterbox->window_handle)) {
        [[maybe_unused]] auto result = restore_visibility(*state);
      } else {
        [[maybe_unused]] auto result = update_position(*state);
      }
      break;
    }

    case WM_HIDE_LETTERBOX: {
      [[maybe_unused]] auto result = hide(*state);
      break;
    }

    case WM_SHOW_LETTERBOX: {
      [[maybe_unused]] auto result = restore_visibility(*state);
      break;
    }
  }

  return DefWindowProc(hwnd, message, wParam, lParam);
}

void CALLBACK win_event_proc(HWINEVENTHOOK /*hook*/, DWORD event, HWND hwnd, LONG idObject,
                             LONG idChild, DWORD /*idEventThread*/, DWORD /*dwmsEventTime*/) {
  auto* state = t_event_app_state;
  if (!state || !state->letterbox->message_window) {
    return;
  }

  auto& letterbox = *state->letterbox;

  // 只处理与目标窗口相关的事件
  if (hwnd != letterbox.target_window) {
    return;
  }

  switch (event) {
    case EVENT_SYSTEM_FOREGROUND:
      PostMessage(letterbox.message_window, WM_TARGET_WINDOW_FOREGROUND, 0, 0);
      break;

    case EVENT_SYSTEM_MINIMIZESTART:
      PostMessage(letterbox.message_window, WM_HIDE_LETTERBOX, 0, 0);
      break;

    case EVENT_OBJECT_DESTROY:
      if (idObject == OBJID_WINDOW && idChild == CHILDID_SELF) {
        PostMessage(letterbox.message_window, WM_HIDE_LETTERBOX, 0, 0);
      }
      break;
  }
}

auto unhook_all_events(LetterboxState& letterbox) -> void {
  if (letterbox.foreground_hook) {
    UnhookWinEvent(letterbox.foreground_hook);
    letterbox.foreground_hook = nullptr;
  }
  if (letterbox.minimize_hook) {
    UnhookWinEvent(letterbox.minimize_hook);
    letterbox.minimize_hook = nullptr;
  }
  if (letterbox.destroy_hook) {
    UnhookWinEvent(letterbox.destroy_hook);
    letterbox.destroy_hook = nullptr;
  }
}

auto event_thread_proc(core::AppState& state, std::stop_token stoken,
                       const LetterboxConfig& /*config*/) -> void {
  auto& letterbox = *state.letterbox;

  t_event_app_state = &state;
  auto tls_guard = wil::scope_exit([]() { t_event_app_state = nullptr; });

  // 注册消息窗口类
  WNDCLASSEX wcMessage = {0};
  wcMessage.cbSize = sizeof(WNDCLASSEX);
  wcMessage.lpfnWndProc = message_wnd_proc;
  wcMessage.hInstance = letterbox.instance;
  wcMessage.lpszClassName = L"SpinningMomoLetterboxMessageClass";

  if (!RegisterClassEx(&wcMessage)) {
    return;
  }
  auto class_guard = wil::scope_exit([&letterbox]() {
    UnregisterClass(L"SpinningMomoLetterboxMessageClass", letterbox.instance);
  });

  // 创建消息窗口（同时为本线程建立消息队列）
  letterbox.message_window =
      CreateWindowExW(0, L"SpinningMomoLetterboxMessageClass", L"LetterboxMessage", WS_OVERLAPPED,
                      0, 0, 0, 0, HWND_MESSAGE, nullptr, letterbox.instance, &state);

  if (!letterbox.message_window) {
    return;
  }

  letterbox.event_thread_id.store(GetCurrentThreadId(), std::memory_order_release);
  auto window_guard = wil::scope_exit([&letterbox]() {
    letterbox.event_thread_id.store(0, std::memory_order_release);
    if (letterbox.message_window) {
      DestroyWindow(letterbox.message_window);
      letterbox.message_window = nullptr;
    }
  });

  if (stoken.stop_requested()) {
    return;
  }

  // 关联消息窗口与状态
  SetWindowLongPtr(letterbox.message_window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

  // 按需订阅三个精确 WinEvent，避免大区间订阅带来的无关事件唤醒
  auto hook_guard = wil::scope_exit([&letterbox]() { unhook_all_events(letterbox); });
  if (letterbox.target_window) {
    GetWindowThreadProcessId(letterbox.target_window, &letterbox.target_process_id);

    const DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    letterbox.foreground_hook =
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, win_event_proc,
                        letterbox.target_process_id, 0, flags);
    letterbox.minimize_hook =
        SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART, nullptr,
                        win_event_proc, letterbox.target_process_id, 0, flags);
    letterbox.destroy_hook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr,
                                             win_event_proc, letterbox.target_process_id, 0, flags);
  }

  // 消息循环
  MSG msg{};
  while (!stoken.stop_requested()) {
    BOOL result = GetMessage(&msg, nullptr, 0, 0);
    if (result <= 0) {
      break;
    }
    TranslateMessage(&msg);
    DispatchMessage(&msg);
  }
}

// 启动事件监听
auto start_event_monitoring(core::AppState& state, const LetterboxConfig& config)
    -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (letterbox.event_thread.joinable()) {
    return {};  // 已经在运行
  }

  try {
    letterbox.event_thread = std::jthread(
        [&state, config](std::stop_token stoken) { event_thread_proc(state, stoken, config); });
    return {};
  } catch (const std::exception& e) {
    return std::unexpected{std::format("Failed to start event thread: {}", e.what())};
  }
}

auto show(core::AppState& state, HWND target_window,
          const utils::display::MonitorInfo& working_monitor) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;
  if (!letterbox.is_initialized) {
    if (auto result = initialize(state, GetModuleHandle(nullptr)); !result) {
      return std::unexpected{"Failed to initialize letterbox: " + result.error()};
    }
  }
  letterbox.target_window = target_window;
  letterbox.working_monitor = working_monitor;
  return restore_visibility(state);
}

// 停止事件监听
auto stop_event_monitoring(core::AppState& state) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (letterbox.event_thread.joinable()) {
    letterbox.event_thread.request_stop();
    if (DWORD tid = letterbox.event_thread_id.load(std::memory_order_acquire); tid != 0) {
      PostThreadMessage(tid, WM_QUIT, 0, 0);
    }
    letterbox.event_thread.join();
  }

  return {};
}

// 关闭
auto shutdown(core::AppState& state) -> std::expected<void, std::string> {
  auto& letterbox = *state.letterbox;

  if (!letterbox.is_initialized) {
    return {};
  }

  // 隐藏窗口
  [[maybe_unused]] auto hide_result = hide(state);
  // 记录错误但继续清理

  // 停止事件监听
  [[maybe_unused]] auto stop_result = stop_event_monitoring(state);
  // 记录错误但继续清理

  // 销毁窗口
  if (letterbox.window_handle) {
    DestroyWindow(letterbox.window_handle);
    letterbox.window_handle = nullptr;
  }

  // 注销窗口类
  UnregisterClass(L"LetterboxWindowClass", letterbox.instance);

  letterbox.is_initialized = false;

  Logger().debug("Letterbox shutdown successfully");

  return {};
}

}  // namespace features::letterbox
