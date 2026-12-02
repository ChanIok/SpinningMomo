#include "features/window_control/window_control.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/state.hpp"
#include "features/settings/state.hpp"
#include "features/window_control/state.hpp"
#include "ui/floating_window/state.hpp"
#include "utils/display/display.hpp"
#include "utils/logger/logger.hpp"
#include "utils/string/string.hpp"

namespace features::window_control {

auto resolve_working_monitor(const core::AppState& state)
    -> std::expected<utils::display::MonitorInfo, std::string> {
  const auto& device_path = state.settings->raw.window.monitor_device_path;
  if (!device_path.empty()) {
    auto monitor_info = utils::display::get_monitor_by_device_path(device_path);
    if (monitor_info) {
      return monitor_info;
    }
    // 固定显示器不可用时临时使用主屏，保留选择以便重新连接后恢复。
    Logger().warn("Selected display unavailable, falling back to primary display: {}",
                  monitor_info.error());
    return utils::display::get_primary_monitor();
  }
  const auto& fw = *state.floating_window;
  return utils::display::get_working_monitor(fw.window.hwnd, fw.window.is_visible);
}

constexpr int kWindowSizeAlignment = 8;
constexpr int kAlignmentSearchRadius = 16;

auto get_virtual_screen_rect() -> RECT {
  return RECT{
      .left = GetSystemMetrics(SM_XVIRTUALSCREEN),
      .top = GetSystemMetrics(SM_YVIRTUALSCREEN),
      .right = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
      .bottom = GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN),
  };
}

auto are_rects_equal(const RECT& lhs, const RECT& rhs) -> bool {
  return lhs.left == rhs.left && lhs.top == rhs.top && lhs.right == rhs.right &&
         lhs.bottom == rhs.bottom;
}

auto is_rect_similar(const RECT& lhs, const RECT& rhs, int tolerance) -> bool {
  return std::abs(lhs.left - rhs.left) <= tolerance && std::abs(lhs.top - rhs.top) <= tolerance &&
         std::abs(lhs.right - rhs.right) <= tolerance &&
         std::abs(lhs.bottom - rhs.bottom) <= tolerance;
}

auto reset_center_lock_tracking(WindowControlState& window_control) -> void {
  window_control.center_lock_owned = false;
  window_control.last_center_lock_rect = RECT{};
}

auto reset_layered_capture_workaround_tracking(WindowControlState& window_control) -> void {
  window_control.layered_capture_workaround_owned = false;
  window_control.layered_capture_workaround_hwnd = nullptr;
}

// GetWindowLong：返回值为 0 时可能是合法样式，需用 LastError 区分失败。
auto get_window_long_checked(HWND hwnd, int index, const char* field_label)
    -> std::expected<LONG, std::string> {
  SetLastError(0);
  const LONG value = GetWindowLong(hwnd, index);
  if (value == 0 && GetLastError() != 0) {
    return std::unexpected{std::format("Failed to get window {} (GetWindowLong).", field_label)};
  }
  return value;
}

// SetWindowLong：成功时返回先前值，先前值也可能为 0。
auto set_window_long_checked(HWND hwnd, int index, LONG new_value, std::string error_message)
    -> std::expected<void, std::string> {
  SetLastError(0);
  if (SetWindowLong(hwnd, index, new_value) == 0 && GetLastError() != 0) {
    return std::unexpected{std::move(error_message)};
  }
  return {};
}

auto set_layered_window_style(HWND hwnd, DWORD ex_style, bool enabled)
    -> std::expected<DWORD, std::string> {
  DWORD next_style = enabled ? (ex_style | WS_EX_LAYERED) : (ex_style & ~WS_EX_LAYERED);
  if (next_style == ex_style) {
    return ex_style;
  }

  SetLastError(0);
  if (SetWindowLong(hwnd, GWL_EXSTYLE, next_style) == 0 && GetLastError() != 0) {
    return std::unexpected{enabled ? "Failed to enable layered window style (SetWindowLong)."
                                   : "Failed to disable layered window style (SetWindowLong)."};
  }

  return next_style;
}

auto release_layered_capture_workaround_if_owned(WindowControlState& window_control, HWND hwnd)
    -> std::expected<void, std::string> {
  if (!window_control.layered_capture_workaround_owned ||
      window_control.layered_capture_workaround_hwnd != hwnd) {
    return {};
  }

  if (!hwnd || !IsWindow(hwnd)) {
    reset_layered_capture_workaround_tracking(window_control);
    return {};
  }

  auto ex_style_long = get_window_long_checked(hwnd, GWL_EXSTYLE, "ex style");
  if (!ex_style_long) {
    return std::unexpected{ex_style_long.error()};
  }
  const DWORD ex_style = static_cast<DWORD>(*ex_style_long);

  auto release_result = set_layered_window_style(hwnd, ex_style, false);
  if (!release_result) {
    return std::unexpected{release_result.error()};
  }

  reset_layered_capture_workaround_tracking(window_control);
  return {};
}

auto apply_layered_capture_workaround(core::AppState& state, HWND hwnd, int width, int height,
                                      DWORD ex_style,
                                      const utils::display::MonitorInfo& monitor_info)
    -> std::expected<DWORD, std::string> {
  auto* window_control = state.window_control.get();
  if (!window_control) {
    return ex_style;
  }

  const int screen_w = utils::display::rect_width(monitor_info.monitor_rect);
  const int screen_h = utils::display::rect_height(monitor_info.monitor_rect);
  const bool oversized = width > screen_w || height > screen_h;
  const bool workaround_enabled =
      state.settings && state.settings->raw.window.enable_layered_capture_workaround;

  if (window_control->layered_capture_workaround_owned &&
      window_control->layered_capture_workaround_hwnd != hwnd) {
    if (auto release_result = release_layered_capture_workaround_if_owned(
            *window_control, window_control->layered_capture_workaround_hwnd);
        !release_result) {
      return std::unexpected{release_result.error()};
    }
  }

  if (workaround_enabled && oversized) {
    const bool already_layered = (ex_style & WS_EX_LAYERED) != 0;
    auto apply_result = set_layered_window_style(hwnd, ex_style, true);
    if (!apply_result) {
      return std::unexpected{apply_result.error()};
    }

    if (!already_layered) {
      window_control->layered_capture_workaround_owned = true;
      window_control->layered_capture_workaround_hwnd = hwnd;
    } else if (!window_control->layered_capture_workaround_owned ||
               window_control->layered_capture_workaround_hwnd != hwnd) {
      reset_layered_capture_workaround_tracking(*window_control);
    }

    return apply_result.value();
  }

  if (auto release_result = release_layered_capture_workaround_if_owned(*window_control, hwnd);
      !release_result) {
    return std::unexpected{release_result.error()};
  }

  auto refreshed = get_window_long_checked(hwnd, GWL_EXSTYLE, "ex style");
  if (!refreshed) {
    return std::unexpected{refreshed.error()};
  }
  return static_cast<DWORD>(*refreshed);
}

auto get_clip_rect() -> std::optional<RECT> {
  RECT clip_rect{};
  if (!GetClipCursor(&clip_rect)) {
    return std::nullopt;
  }

  return clip_rect;
}

auto is_clip_cursor_active(const RECT& clip_rect) -> bool {
  // 仅在 clip 与虚拟屏“完全一致”时才视为未激活。
  // 全屏/无边框全屏场景下常见 1px 内缩（例如 [1,1,w-1,h-1]），
  // 不能再被判成 inactive，否则中心锁逻辑永远不触发。
  return !are_rects_equal(clip_rect, get_virtual_screen_rect());
}

auto get_window_process_id(HWND hwnd) -> DWORD {
  DWORD process_id = 0;
  GetWindowThreadProcessId(hwnd, &process_id);
  return process_id;
}

auto get_client_rect_in_screen_coords(HWND hwnd) -> std::optional<RECT> {
  RECT client_rect{};
  if (!GetClientRect(hwnd, &client_rect)) {
    return std::nullopt;
  }

  POINT top_left{client_rect.left, client_rect.top};
  POINT bottom_right{client_rect.right, client_rect.bottom};
  if (!ClientToScreen(hwnd, &top_left) || !ClientToScreen(hwnd, &bottom_right)) {
    return std::nullopt;
  }

  return RECT{
      .left = top_left.x,
      .top = top_left.y,
      .right = bottom_right.x,
      .bottom = bottom_right.y,
  };
}

auto calculate_center_lock_rect(const RECT& client_rect) -> RECT {
  const int center_x = (client_rect.left + client_rect.right) / 2;
  const int center_y = (client_rect.top + client_rect.bottom) / 2;
  const int half_size = kCenterLockSize / 2;

  return RECT{
      .left = center_x - half_size,
      .top = center_y - half_size,
      .right = center_x + half_size,
      .bottom = center_y + half_size,
  };
}

auto release_center_lock_if_owned(WindowControlState& window_control) -> void {
  if (!window_control.center_lock_owned) {
    return;
  }

  // 只有当前 ClipCursor 仍然等于我们上次设置的小矩形时才释放。
  // 如果游戏已经重新写入了新的 clip 区域，这里应当让游戏继续接管。
  auto current_clip_rect = get_clip_rect();
  if (current_clip_rect &&
      are_rects_equal(*current_clip_rect, window_control.last_center_lock_rect)) {
    ClipCursor(nullptr);
  }

  reset_center_lock_tracking(window_control);
}

auto process_center_lock_monitor(core::AppState& state) -> void {
  if (!state.window_control || !state.settings) {
    return;
  }

  auto& window_control = *state.window_control;
  // 任一前置条件不满足时，都回到“若是我们接管的 clip，则安全释放”的统一收口。
  auto revert = [&]() { release_center_lock_if_owned(window_control); };

  const auto& window_settings = state.settings->raw.window;
  if (!window_settings.center_lock_cursor || window_settings.target_title.empty()) {
    revert();
    return;
  }

  // 虚拟屏叠加层运行时，游戏已隔离在虚拟屏且由 overlay 独占管理 ClipCursor，
  // 中心锁监控必须让出控制权，避免把 overlay 的 game_rect 裁剪区误判为游戏锁鼠并强行缩到中心。
  if (state.overlay && state.overlay->running.load(std::memory_order_acquire) &&
      state.overlay->mode == features::overlay::OverlayMode::VirtualDisplay) {
    revert();
    return;
  }

  HWND foreground_window = GetForegroundWindow();
  if (!foreground_window || !IsWindow(foreground_window)) {
    revert();
    return;
  }

  auto configured_title = utils::string::FromUtf8(window_settings.target_title);
  // 这里先根据设置解析目标 HWND，再比较 foreground HWND。
  // 不再直接读取前台窗口标题，避免退出阶段对本进程窗口发送同步文本消息而死锁。
  auto target_window = find_target_window(configured_title);
  if (!target_window || foreground_window != *target_window) {
    revert();
    return;
  }

  auto clip_rect = get_clip_rect();
  if (!clip_rect || !is_clip_cursor_active(*clip_rect)) {
    revert();
    return;
  }

  auto client_rect = get_client_rect_in_screen_coords(*target_window);
  if (!client_rect) {
    revert();
    return;
  }

  const auto center_lock_rect = calculate_center_lock_rect(*client_rect);
  if (are_rects_equal(*clip_rect, center_lock_rect)) {
    window_control.center_lock_owned = true;
    window_control.last_center_lock_rect = center_lock_rect;
    return;
  }

  if (!is_rect_similar(*clip_rect, *client_rect, kClipTolerance)) {
    revert();
    return;
  }

  SetLastError(0);
  if (!ClipCursor(&center_lock_rect)) {
    revert();
    return;
  }

  window_control.center_lock_owned = true;
  window_control.last_center_lock_rect = center_lock_rect;
}

auto center_lock_monitor_thread_proc(core::AppState& state, std::stop_token stop_token) -> void {
  auto& window_control = *state.window_control;
  // stop_token 触发时立即唤醒 wait_for，使 shutdown 阶段的 join() 可以快速返回。
  std::stop_callback on_stop(
      stop_token, [&window_control]() { window_control.center_lock_monitor_cv.notify_all(); });
  std::unique_lock lock(window_control.center_lock_monitor_mutex);

  while (!stop_token.stop_requested()) {
    // 监控逻辑不需要持有互斥量；这里只把锁用于可中断等待。
    lock.unlock();
    process_center_lock_monitor(state);
    lock.lock();
    window_control.center_lock_monitor_cv.wait_for(lock, kCenterLockPollInterval);
  }

  if (state.window_control) {
    release_center_lock_if_owned(*state.window_control);
  }
}

auto get_window_title(HWND hwnd) -> std::expected<std::wstring, std::string> {
  if (!hwnd || !IsWindow(hwnd)) {
    return std::unexpected{"Failed to read title: Invalid window handle."};
  }

  const int title_length = GetWindowTextLengthW(hwnd);
  if (title_length <= 0) {
    return std::unexpected{"Failed to read title: Target window has no title."};
  }

  std::vector<wchar_t> buffer(static_cast<std::size_t>(title_length) + 1);
  const int copied = GetWindowTextW(hwnd, buffer.data(), static_cast<int>(buffer.size()));
  if (copied <= 0) {
    return std::unexpected{"Failed to read target window title."};
  }

  return std::wstring(buffer.data(), static_cast<std::size_t>(copied));
}

// 查找目标窗口
auto find_target_window(const std::wstring& configured_title) -> std::expected<HWND, std::string> {
  if (configured_title.empty()) {
    return std::unexpected{"Target window not found. Please ensure the game is running."};
  }

  for (const auto& window : get_visible_windows()) {
    if (window.title == configured_title) {
      return window.handle;
    }
  }

  return std::unexpected{"Target window not found. Please ensure the game is running."};
}

// 调整窗口大小并居中
auto resize_and_center_window(core::AppState& state, HWND hwnd, int width, int height,
                              const utils::display::MonitorInfo& monitor_info, bool activate,
                              bool force_borderless) -> std::expected<void, std::string> {
  if (!hwnd || !IsWindow(hwnd)) {
    return std::unexpected{"Failed to resize window: Invalid window handle provided."};
  }

  const auto& screen_rect = monitor_info.monitor_rect;
  const int screen_w = utils::display::rect_width(screen_rect);
  const int screen_h = utils::display::rect_height(screen_rect);

  auto style_long = get_window_long_checked(hwnd, GWL_STYLE, "style");
  if (!style_long) {
    return std::unexpected{style_long.error()};
  }
  DWORD style = static_cast<DWORD>(*style_long);

  auto ex_style_long = get_window_long_checked(hwnd, GWL_EXSTYLE, "ex style");
  if (!ex_style_long) {
    return std::unexpected{ex_style_long.error()};
  }
  DWORD exStyle = static_cast<DWORD>(*ex_style_long);

  auto ex_style_result =
      apply_layered_capture_workaround(state, hwnd, width, height, exStyle, monitor_info);
  if (!ex_style_result) {
    return std::unexpected{ex_style_result.error()};
  }
  exStyle = ex_style_result.value();

  const UINT dpi_before = GetDpiForWindow(hwnd);
  const HMONITOR monitor_before = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  const HMONITOR target_monitor = MonitorFromRect(&screen_rect, MONITOR_DEFAULTTONEAREST);
  const bool crossing_monitor =
      monitor_before != nullptr && target_monitor != nullptr && monitor_before != target_monitor;
  const UINT target_dpi =
      crossing_monitor ? utils::display::get_monitor_effective_dpi(target_monitor) : 0;
  const bool crossing_dpi =
      crossing_monitor && dpi_before != 0 && target_dpi != 0 && dpi_before != target_dpi;

  UINT flags = SWP_NOZORDER;
  if (!activate) {
    flags |= SWP_NOACTIVATE;
  }

  // 如果是有边框窗口且需要超出屏幕尺寸（或强制无边框，例如迁往更大的虚拟屏），转换为无边框
  const bool should_be_borderless = force_borderless || width >= screen_w || height >= screen_h;
  bool style_changed = false;

  // 跨不同 DPI 显示器（96->144 与 144->96 双向均会复现）以无边框 WS_POPUP 直接切换时，
  // UE5 处理 WM_DPICHANGED 容易把无边框窗口塌陷成 65535x2/65535x0。
  // 仅在实际跨 DPI 时临时切为有边框 WS_OVERLAPPEDWINDOW 完成切换，避免同 DPI
  // 多屏普通模式多出边框闪烁。
  if (crossing_dpi && should_be_borderless && ((style & WS_POPUP) != 0)) {
    DWORD transit_style = (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW;
    if (auto r =
            set_window_long_checked(hwnd, GWL_STYLE, static_cast<LONG>(transit_style),
                                    "Failed to enable bordered transit style (SetWindowLong).");
        !r) {
      return std::unexpected{r.error()};
    }

    const int transit_w = std::min(width, screen_w);
    const int transit_h = std::min(height, screen_h);
    const int transit_left = screen_rect.left + (screen_w - transit_w) / 2;
    const int transit_top = screen_rect.top + (screen_h - transit_h) / 2;

    if (!SetWindowPos(hwnd, nullptr, transit_left, transit_top, transit_w, transit_h,
                      flags | SWP_FRAMECHANGED)) {
      return std::unexpected{"Failed to move window across monitor with bordered transit."};
    }

    if (auto r = set_window_long_checked(hwnd, GWL_STYLE, static_cast<LONG>(style),
                                         "Failed to restore borderless style (SetWindowLong).");
        !r) {
      return std::unexpected{r.error()};
    }
    style_changed = true;
  } else if ((style & WS_OVERLAPPEDWINDOW) && should_be_borderless) {
    style &= ~(WS_OVERLAPPEDWINDOW);
    style |= WS_POPUP;
    if (auto r = set_window_long_checked(hwnd, GWL_STYLE, static_cast<LONG>(style),
                                         "Failed to remove window border (SetWindowLong).");
        !r) {
      return std::unexpected{r.error()};
    }
    style_changed = true;
  }
  // 如果是无边框窗口且尺寸小于屏幕且未强制无边框，转换为有边框
  else if ((style & WS_POPUP) && !should_be_borderless) {
    style &= ~(WS_POPUP);
    style |= WS_OVERLAPPEDWINDOW;
    if (auto r = set_window_long_checked(hwnd, GWL_STYLE, static_cast<LONG>(style),
                                         "Failed to restore window border (SetWindowLong).");
        !r) {
      return std::unexpected{r.error()};
    }
    style_changed = true;
  }

  // 调整窗口大小
  RECT rect = {0, 0, width, height};
  if (!AdjustWindowRectEx(&rect, style, FALSE, exStyle)) {
    return std::unexpected{"Failed to calculate window rectangle (AdjustWindowRectEx)."};
  }

  // 使用 rect 的 left 和 top 值来调整位置这些值通常是负数
  int totalWidth = rect.right - rect.left;
  int totalHeight = rect.bottom - rect.top;
  int borderOffsetX = rect.left;  // 左边框的偏移量（负值）
  int borderOffsetY = rect.top;   // 顶部边框的偏移量（负值）

  // 计算屏幕中心位置，考虑边框偏移
  int newLeft = screen_rect.left + (screen_w - width) / 2 + borderOffsetX;
  int newTop = screen_rect.top + (screen_h - height) / 2 + borderOffsetY;

  const UINT final_flags = style_changed ? (flags | SWP_FRAMECHANGED) : flags;

  // 设置新的窗口大小和位置
  if (!SetWindowPos(hwnd, nullptr, newLeft, newTop, totalWidth, totalHeight, final_flags)) {
    return std::unexpected{"Failed to set window position and size (SetWindowPos)."};
  }

  const UINT dpi_after = GetDpiForWindow(hwnd);
  if (dpi_before != 0 && dpi_after != 0 && dpi_before != dpi_after) {
    RECT rect_after_first{};
    GetClientRect(hwnd, &rect_after_first);
    const int first_w = rect_after_first.right - rect_after_first.left;
    const int first_h = rect_after_first.bottom - rect_after_first.top;

    if (first_w != width || first_h != height) {
      if (!SetWindowPos(hwnd, nullptr, newLeft, newTop, totalWidth, totalHeight,
                        flags | SWP_FRAMECHANGED)) {
        return std::unexpected{
            "Failed to re-apply window position and size after DPI change (SetWindowPos)."};
      }
      RECT rect_after_second{};
      GetClientRect(hwnd, &rect_after_second);
      Logger().info("Cross-DPI transform settled (dpi {}->{}, client {}x{} -> {}x{}, target {}x{})",
                    dpi_before, dpi_after, first_w, first_h,
                    rect_after_second.right - rect_after_second.left,
                    rect_after_second.bottom - rect_after_second.top, width, height);
    } else {
      Logger().info("Cross-DPI transform settled (dpi {}->{}, client {}x{}, target {}x{})",
                    dpi_before, dpi_after, first_w, first_h, width, height);
    }
  }

  // 窗口调整成功后，始终将任务栏置底
  if (HWND taskbar = FindWindow(L"Shell_TrayWnd", nullptr)) {
    SetWindowPos(taskbar, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }

  return {};
}

// 获取所有可见窗口的列表
auto get_visible_windows() -> std::vector<WindowInfo> {
  std::vector<WindowInfo> windows;

  // 回调函数
  auto enumWindowsProc = [](HWND hwnd, LPARAM lParam) -> BOOL {
    wchar_t windowText[256];

    if (!IsWindowVisible(hwnd)) {
      return TRUE;
    }
    // 跳过本进程窗口，避免锁鼠监控把浮窗 / WebView / 菜单等误当作候选目标，
    // 也顺带规避本进程窗口文本读取带来的同步消息风险。
    if (get_window_process_id(hwnd) == GetCurrentProcessId()) {
      return TRUE;
    }
    if (!GetWindowText(hwnd, windowText, 256)) {
      return TRUE;
    }

    auto* windows_ptr = reinterpret_cast<std::vector<WindowInfo>*>(lParam);
    if (windowText[0] != '\0') {  // 只收集有标题的窗口
      windows_ptr->push_back({hwnd, windowText});
    }

    return TRUE;
  };

  EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&windows));
  return windows;
}

// 切换窗口边框
auto toggle_window_border(HWND hwnd) -> std::expected<bool, std::string> {
  if (!hwnd || !IsWindow(hwnd)) {
    return std::unexpected{"Failed to toggle window border: Invalid window handle provided."};
  }

  auto style_long = get_window_long_checked(hwnd, GWL_STYLE, "style");
  if (!style_long) {
    return std::unexpected{style_long.error()};
  }
  LONG style = *style_long;

  // 检查当前是否有边框
  bool hasBorder = (style & WS_OVERLAPPEDWINDOW) != 0;

  if (hasBorder) {
    // 移除边框样式
    style &= ~WS_OVERLAPPEDWINDOW;
    style |= WS_POPUP;  // 添加WS_POPUP样式
  } else {
    // 添加边框样式
    style &= ~WS_POPUP;  // 移除WS_POPUP样式
    style |= WS_OVERLAPPEDWINDOW;
  }

  if (auto r = set_window_long_checked(hwnd, GWL_STYLE, style,
                                       "Failed to apply new window style (SetWindowLong).");
      !r) {
    return std::unexpected{r.error()};
  }

  // 强制窗口重绘和重新布局
  if (!SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED)) {
    return std::unexpected{"Failed to force window repaint (SetWindowPos)."};
  }

  // 返回切换后的状态
  return !hasBorder;
}

// 统一兜底比例，避免异常配置或计算中出现 0/NaN 后继续扩散。
auto normalize_ratio(double ratio) -> double {
  if (std::isfinite(ratio) && ratio > 0.0) {
    return ratio;
  }

  return 16.0 / 9.0;
}

// Default 分辨率在菜单预设里表示 0x0，不是一个真实像素尺寸。
auto is_default_resolution_preset(const ResolutionPresetInput& resolution_preset) -> bool {
  return resolution_preset.base_width == 0 && resolution_preset.base_height == 0;
}

// 四舍五入到指定倍数，仅作为候选搜索的中心点使用。
auto round_to_multiple(int value, int multiple) -> int {
  if (value <= 0) {
    return multiple;
  }

  return ((value + multiple / 2) / multiple) * multiple;
}

struct ResolutionBounds {
  int max_width = 0;
  int max_height = 0;
};

// 对齐 Default 分辨率时需要保留“屏幕内可容纳”的语义，因此支持可选边界。
auto is_within_bounds(const Resolution& resolution, const std::optional<ResolutionBounds>& bounds)
    -> bool {
  if (resolution.width <= 0 || resolution.height <= 0) {
    return false;
  }

  if (!bounds) {
    return true;
  }

  return resolution.width <= bounds->max_width && resolution.height <= bounds->max_height;
}

// 将目标尺寸修正为 8 的倍数。
// 排序优先级是：比例误差最小，其次接近原始目标尺寸，最后接近原始面积。
auto align_resolution_to_multiple(const Resolution& target, double ratio,
                                  const std::optional<ResolutionBounds>& bounds = std::nullopt)
    -> Resolution {
  if (target.width <= 0 || target.height <= 0) {
    return target;
  }

  ratio = normalize_ratio(ratio);

  struct Candidate {
    Resolution resolution;
    double ratio_error = 0.0;
    double distance = 0.0;
  };

  auto make_candidate = [&](int width, int height) -> std::optional<Candidate> {
    Resolution resolution{.width = width, .height = height};
    if (!is_within_bounds(resolution, bounds)) {
      return std::nullopt;
    }

    const double candidate_ratio = static_cast<double>(width) / height;
    const double ratio_error = std::abs(candidate_ratio - ratio) / ratio;
    const double width_distance =
        std::abs(width - target.width) / static_cast<double>(std::max(1, target.width));
    const double height_distance =
        std::abs(height - target.height) / static_cast<double>(std::max(1, target.height));

    return Candidate{
        .resolution = resolution,
        .ratio_error = ratio_error,
        .distance = width_distance + height_distance,
    };
  };

  const auto target_area =
      static_cast<std::int64_t>(target.width) * static_cast<std::int64_t>(target.height);
  auto is_better = [target_area](const Candidate& candidate, const Candidate& best) -> bool {
    constexpr double epsilon = 1e-12;
    if (candidate.ratio_error + epsilon < best.ratio_error) {
      return true;
    }
    if (best.ratio_error + epsilon < candidate.ratio_error) {
      return false;
    }

    if (candidate.distance + epsilon < best.distance) {
      return true;
    }
    if (best.distance + epsilon < candidate.distance) {
      return false;
    }

    const auto candidate_area =
        static_cast<std::int64_t>(candidate.resolution.width) * candidate.resolution.height;
    const auto best_area =
        static_cast<std::int64_t>(best.resolution.width) * best.resolution.height;
    return std::abs(candidate_area - target_area) < std::abs(best_area - target_area);
  };

  // 不能分别四舍五入宽高，否则容易把比例破坏得比必要更多。
  // 这里在目标尺寸附近枚举少量 8 倍数候选：先比比例误差，再比尺寸接近程度。
  const int base_width = round_to_multiple(target.width, kWindowSizeAlignment);
  const int base_height = round_to_multiple(target.height, kWindowSizeAlignment);

  std::optional<Candidate> best;
  for (int width_offset = -kAlignmentSearchRadius; width_offset <= kAlignmentSearchRadius;
       ++width_offset) {
    const int width = base_width + width_offset * kWindowSizeAlignment;
    for (int height_offset = -kAlignmentSearchRadius; height_offset <= kAlignmentSearchRadius;
         ++height_offset) {
      const int height = base_height + height_offset * kWindowSizeAlignment;
      auto candidate = make_candidate(width, height);
      if (!candidate) {
        continue;
      }

      if (!best || is_better(*candidate, *best)) {
        best = *candidate;
      }
    }
  }

  return best ? best->resolution : target;
}

// 短边模式：分辨率预设的短边固定，长边根据当前比例反推。
auto calculate_resolution_by_short_edge(double ratio, int short_edge, int screen_width,
                                        int screen_height) -> Resolution {
  if (short_edge <= 0) {
    return calculate_resolution_by_screen(ratio, screen_width, screen_height);
  }

  ratio = normalize_ratio(ratio);
  if (ratio >= 1.0) {
    return Resolution{
        .width = static_cast<int>(std::round(short_edge * ratio)),
        .height = short_edge,
    };
  }

  return Resolution{
      .width = short_edge,
      .height = static_cast<int>(std::round(short_edge / ratio)),
  };
}

// 长边模式：分辨率预设的长边固定，短边根据当前比例反推。
// 适合 ADB 场景：模拟器/真机长边有上限（如 1920），按短边模式 21:9 会被推到 2520×1080
// 导致 wm size 失败。固定长边后 1080p 在 21:9 下为 1920×823。
auto calculate_resolution_by_long_edge(double ratio, int long_edge, int screen_width,
                                       int screen_height) -> Resolution {
  if (long_edge <= 0) {
    return calculate_resolution_by_screen(ratio, screen_width, screen_height);
  }

  ratio = normalize_ratio(ratio);
  if (ratio >= 1.0) {
    return Resolution{
        .width = long_edge,
        .height = static_cast<int>(std::round(static_cast<double>(long_edge) / ratio)),
    };
  }

  return Resolution{
      .width = static_cast<int>(std::round(long_edge * ratio)),
      .height = long_edge,
  };
}

// 根据比例和目标面积计算分辨率
auto calculate_resolution_by_area(double ratio, std::uint64_t total_area) -> Resolution {
  ratio = normalize_ratio(ratio);
  double height_d = std::sqrt(static_cast<double>(total_area) / ratio);
  double width_d = height_d * ratio;

  int height = static_cast<int>(std::round(height_d));
  int width = static_cast<int>(std::round(width_d));

  return {width, height};
}

// 根据屏幕尺寸和比例计算分辨率
auto calculate_resolution_by_screen(double ratio, int screen_width, int screen_height)
    -> Resolution {
  ratio = normalize_ratio(ratio);
  if (screen_width <= 0 || screen_height <= 0) {
    return {1920, 1080};
  }
  double screen_ratio = static_cast<double>(screen_width) / screen_height;

  if (ratio > screen_ratio) {
    // 宽比例，以屏幕宽度为基准
    int width = screen_width;
    int height = static_cast<int>(std::round(width / ratio));
    return {width, height};
  } else {
    // 高比例，以屏幕高度为基准
    int height = screen_height;
    int width = static_cast<int>(std::round(height * ratio));
    return {width, height};
  }
}

// 从菜单预设计算最终窗口客户区尺寸。
// 这是比例/分辨率菜单的统一入口，避免切比例和切分辨率走出不同规则。
auto calculate_resolution_from_preset(double ratio, const ResolutionPresetInput& resolution_preset,
                                      const ResolutionCalculationOptions& options) -> Resolution {
  ratio = normalize_ratio(ratio);

  if (is_default_resolution_preset(resolution_preset)) {
    // Default 保持“跟随屏幕可容纳尺寸”的语义，不参与 8 对齐。
    return calculate_resolution_by_screen(ratio, options.screen_width, options.screen_height);
  }

  if (resolution_preset.base_width <= 0 || resolution_preset.base_height <= 0) {
    return calculate_resolution_by_screen(ratio, options.screen_width, options.screen_height);
  }

  Resolution resolution;
  if (options.use_long_edge) {
    // 长边模式把 1080p 理解为“长边为 1920”，规避设备长边上限：
    // 21:9 -> 1920x823，9:16 -> 1080x1920。
    const int long_edge = std::max(resolution_preset.base_width, resolution_preset.base_height);
    resolution = calculate_resolution_by_long_edge(ratio, long_edge, options.screen_width,
                                                   options.screen_height);
  } else if (options.use_short_edge) {
    // 短边模式把 1080p 理解为“短边为 1080”，适合录制构图：
    // 21:9 -> 2520x1080，3:4 -> 1080x1440。
    const int short_edge = std::min(resolution_preset.base_width, resolution_preset.base_height);
    resolution = calculate_resolution_by_short_edge(ratio, short_edge, options.screen_width,
                                                    options.screen_height);
  } else {
    const auto total_area =
        static_cast<std::uint64_t>(resolution_preset.base_width) * resolution_preset.base_height;
    resolution = calculate_resolution_by_area(ratio, total_area);
  }

  if (options.align_to_8) {
    return align_resolution_to_multiple(resolution, ratio);
  }

  return resolution;
}

// 应用窗口变换
auto apply_window_transform(core::AppState& state, HWND target_window, const Resolution& resolution,
                            const utils::display::MonitorInfo& monitor_info,
                            const TransformOptions& options) -> std::expected<void, std::string> {
  auto result =
      resize_and_center_window(state, target_window, resolution.width, resolution.height,
                               monitor_info, options.activate_window, options.force_borderless);
  if (!result) {
    return std::unexpected{result.error()};
  }
  return {};
}

// 重置窗口到屏幕尺寸
auto reset_window_to_screen(core::AppState& state, HWND target_window,
                            const utils::display::MonitorInfo& monitor_info,
                            const TransformOptions& options) -> std::expected<void, std::string> {
  const int screen_width = utils::display::rect_width(monitor_info.monitor_rect);
  const int screen_height = utils::display::rect_height(monitor_info.monitor_rect);
  return apply_window_transform(state, target_window, Resolution{screen_width, screen_height},
                                monitor_info, options);
}

auto start_center_lock_monitor(core::AppState& state) -> std::expected<void, std::string> {
  if (!state.window_control) {
    return std::unexpected{"Window control state is not initialized."};
  }

  auto& window_control = *state.window_control;
  if (window_control.center_lock_monitor_thread.joinable()) {
    return {};
  }

  try {
    window_control.center_lock_monitor_thread = std::jthread([&state](std::stop_token stop_token) {
      center_lock_monitor_thread_proc(state, stop_token);
    });
    Logger().info("Window control center lock monitor started");
    return {};
  } catch (const std::exception& e) {
    return std::unexpected{"Failed to start center lock monitor: " + std::string(e.what())};
  }
}

auto stop_center_lock_monitor(core::AppState& state) -> void {
  if (!state.window_control) {
    return;
  }

  auto& window_control = *state.window_control;
  if (window_control.center_lock_monitor_thread.joinable()) {
    window_control.center_lock_monitor_thread.request_stop();
    window_control.center_lock_monitor_cv.notify_all();
    window_control.center_lock_monitor_thread.join();
  } else {
    release_center_lock_if_owned(window_control);
  }

  if (auto release_result = release_layered_capture_workaround_if_owned(
          window_control, window_control.layered_capture_workaround_hwnd);
      !release_result) {
    Logger().warn("Failed to release layered capture workaround on shutdown: {}",
                  release_result.error());
  }

  Logger().info("Window control center lock monitor stopped");
}

}  // namespace features::window_control
