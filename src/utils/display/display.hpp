#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

namespace utils::display {

struct MonitorInfo {
  RECT monitor_rect{};
  RECT work_rect{};
};

struct MonitorDevice {
  std::string device_path;
  std::string name;
  bool primary = false;
  MonitorInfo info;
};

struct DisplayModeSnapshot {
  std::string device_path;
  UINT32 width = 0;
  UINT32 height = 0;
  DISPLAYCONFIG_ROTATION rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
  POINTL position{};
  DISPLAYCONFIG_RATIONAL refresh_rate{};
};

struct EnsureMonitorFitResult {
  MonitorInfo monitor_info;
  bool mode_changed = false;
  std::optional<DisplayModeSnapshot> previous_mode;
};

// 当前参与桌面显示的屏幕，主屏优先；设备路径用于保存选择，不能保存句柄或列表序号。
auto list_monitors() -> std::expected<std::vector<MonitorDevice>, std::string>;

auto get_monitor_by_device_path(std::string_view device_path)
    -> std::expected<MonitorInfo, std::string>;

// 确保指定显示器当前逻辑尺寸至少容纳 required_width x required_height。
// 若当前模式已满足则不切换；否则从驱动上报模式（含 90° 旋转）中选择面积最小的匹配模式应用。
auto ensure_monitor_fits_size(std::string_view device_path, int required_width, int required_height)
    -> std::expected<EnsureMonitorFitResult, std::string>;

// 将显示器恢复至先前保存的模式快照。
auto restore_monitor_mode(const DisplayModeSnapshot& snapshot) -> std::expected<void, std::string>;

auto get_primary_monitor() -> std::expected<MonitorInfo, std::string>;

// 获取指定显示器的有效 DPI；失败或句柄无效时返回 0。
auto get_monitor_effective_dpi(HMONITOR monitor) -> UINT;

auto rect_width(const RECT& rect) -> int;
auto rect_height(const RECT& rect) -> int;
auto are_rects_equal(const RECT& lhs, const RECT& rhs) -> bool;

// anchor_visible 为 true 且 anchor_hwnd 为有效窗口时，查该窗口最近显示器；否则主屏
auto get_working_monitor(HWND anchor_hwnd, bool anchor_visible)
    -> std::expected<MonitorInfo, std::string>;

}  // namespace utils::display
