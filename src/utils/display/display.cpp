#include "utils/display/display.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/shellscalingapi.hpp"

#include "utils/logger/logger.hpp"
#include "utils/string/string.hpp"

namespace utils::display {

namespace {

struct ActiveDisplayConfig {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
};

auto query_active_display_config() -> std::expected<ActiveDisplayConfig, std::string> {
  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  ActiveDisplayConfig config;
  LONG result = ERROR_SUCCESS;
  // 显示配置可能在两次查询之间变化，缓冲区不足时重新获取大小。
  do {
    result = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
    if (result != ERROR_SUCCESS) {
      return std::unexpected{std::format("Failed to query display configuration size: {}", result)};
    }
    config.paths.resize(path_count);
    config.modes.resize(mode_count);
    result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, config.paths.data(),
                                &mode_count, config.modes.data(), nullptr);
  } while (result == ERROR_INSUFFICIENT_BUFFER);

  if (result != ERROR_SUCCESS) {
    return std::unexpected{std::format("Failed to query display configuration: {}", result)};
  }

  config.paths.resize(path_count);
  config.modes.resize(mode_count);
  return config;
}

struct MatchedDisplayPath {
  size_t path_index = 0;
  size_t source_mode_index = 0;
  std::wstring gdi_name;
};

auto find_path_by_device_path(const ActiveDisplayConfig& config, std::string_view device_path)
    -> std::expected<MatchedDisplayPath, std::string> {
  const auto target_path_wide = utils::string::FromUtf8(std::string(device_path));

  for (size_t i = 0; i < config.paths.size(); ++i) {
    const auto& path = config.paths[i];
    DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
    target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                     path.targetInfo.adapterId, path.targetInfo.id};
    if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) {
      continue;
    }
    if (_wcsicmp(target.monitorDevicePath, target_path_wide.c_str()) != 0) {
      continue;
    }

    const UINT32 src_idx = path.sourceInfo.modeInfoIdx;
    if (src_idx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || src_idx >= config.modes.size() ||
        config.modes[src_idx].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
      return std::unexpected{"Target display has no active source mode."};
    }

    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
    if (const LONG res = DisplayConfigGetDeviceInfo(&source.header); res != ERROR_SUCCESS) {
      return std::unexpected{std::format("Failed to query display source name: {}", res)};
    }

    return MatchedDisplayPath{
        .path_index = i,
        .source_mode_index = src_idx,
        .gdi_name = source.viewGdiDeviceName,
    };
  }

  return std::unexpected{"The selected display is not connected. Please select another display."};
}

// 调整副屏/虚拟屏尺寸时保持与其它显示器不重叠且边界相接，
// 防止因坐标与主屏交叠被 SetDisplayConfig 拒绝。
auto compute_non_overlapping_position(const ActiveDisplayConfig& config, size_t target_source_index,
                                      const DISPLAYCONFIG_SOURCE_MODE& current_source,
                                      UINT32 new_width, UINT32 new_height) -> POINTL {
  bool has_other = false;
  RECT other_bounds{};
  for (size_t i = 0; i < config.modes.size(); ++i) {
    if (i == target_source_index ||
        config.modes[i].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
      continue;
    }
    const auto& sm = config.modes[i].sourceMode;
    RECT r{
        sm.position.x,
        sm.position.y,
        sm.position.x + static_cast<LONG>(sm.width),
        sm.position.y + static_cast<LONG>(sm.height),
    };
    if (!has_other) {
      other_bounds = r;
      has_other = true;
    } else {
      other_bounds.left = std::min(other_bounds.left, r.left);
      other_bounds.top = std::min(other_bounds.top, r.top);
      other_bounds.right = std::max(other_bounds.right, r.right);
      other_bounds.bottom = std::max(other_bounds.bottom, r.bottom);
    }
  }

  if (!has_other) {
    return current_source.position;
  }

  const LONG old_left = current_source.position.x;
  const LONG old_top = current_source.position.y;
  const LONG old_right = old_left + static_cast<LONG>(current_source.width);
  const LONG old_bottom = old_top + static_cast<LONG>(current_source.height);

  if (old_right <= other_bounds.left) {
    return POINTL{old_right - static_cast<LONG>(new_width), old_top};
  }
  if (old_left >= other_bounds.right) {
    return POINTL{old_left, old_top};
  }
  if (old_bottom <= other_bounds.top) {
    return POINTL{old_left, old_bottom - static_cast<LONG>(new_height)};
  }
  if (old_top >= other_bounds.bottom) {
    return POINTL{old_left, old_top};
  }

  return POINTL{other_bounds.right, other_bounds.top};
}

}  // namespace

auto rect_width(const RECT& rect) -> int { return rect.right - rect.left; }

auto rect_height(const RECT& rect) -> int { return rect.bottom - rect.top; }

auto are_rects_equal(const RECT& lhs, const RECT& rhs) -> bool {
  return lhs.left == rhs.left && lhs.top == rhs.top && lhs.right == rhs.right &&
         lhs.bottom == rhs.bottom;
}

auto query_monitor_info(HMONITOR monitor) -> std::expected<MonitorInfo, std::string> {
  if (!monitor) {
    return std::unexpected{"Invalid monitor handle."};
  }

  MONITORINFO monitor_info{.cbSize = sizeof(MONITORINFO)};
  if (!GetMonitorInfoW(monitor, &monitor_info)) {
    return std::unexpected{
        std::format("Failed to query monitor info (GetMonitorInfoW), error: {}", GetLastError())};
  }

  return MonitorInfo{.monitor_rect = monitor_info.rcMonitor, .work_rect = monitor_info.rcWork};
}

auto list_monitors() -> std::expected<std::vector<MonitorDevice>, std::string> {
  auto config = query_active_display_config();
  if (!config) {
    return std::unexpected{config.error()};
  }

  struct TargetInfo {
    std::wstring gdi_name;
    std::string device_path;
    std::string name;
  };
  std::vector<TargetInfo> targets;
  for (const auto& path : config->paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
    LONG result = DisplayConfigGetDeviceInfo(&source.header);
    if (result != ERROR_SUCCESS) {
      return std::unexpected{std::format("Failed to query display source name: {}", result)};
    }
    DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
    target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                     path.targetInfo.adapterId, path.targetInfo.id};
    result = DisplayConfigGetDeviceInfo(&target.header);
    if (result != ERROR_SUCCESS) {
      return std::unexpected{std::format("Failed to query display target name: {}", result)};
    }
    targets.push_back({source.viewGdiDeviceName, utils::string::ToUtf8(target.monitorDevicePath),
                       utils::string::ToUtf8(target.monitorFriendlyDeviceName)});
  }

  struct Enumeration {
    const std::vector<TargetInfo>& targets;
    std::vector<MonitorDevice> monitors;
    std::string error;
  } enumeration{targets, {}, {}};
  const auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
    auto& enumeration = *reinterpret_cast<Enumeration*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) {
      enumeration.error = std::format("Failed to query display monitor: {}", GetLastError());
      return FALSE;
    }
    // 镜像模式下多个物理输出共享同一个桌面区域，只提供一个可放置窗口的屏幕选项。
    const auto target = std::ranges::find_if(enumeration.targets, [&](const auto& target) {
      return _wcsicmp(target.gdi_name.c_str(), info.szDevice) == 0;
    });
    if (target != enumeration.targets.end() && !target->device_path.empty()) {
      enumeration.monitors.push_back({target->device_path,
                                      target->name,
                                      (info.dwFlags & MONITORINFOF_PRIMARY) != 0,
                                      {info.rcMonitor, info.rcWork}});
    }
    return TRUE;
  };
  if (!EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&enumeration))) {
    return std::unexpected{enumeration.error.empty() ? "Failed to enumerate display monitors."
                                                     : enumeration.error};
  }
  std::ranges::sort(enumeration.monitors, [](const auto& lhs, const auto& rhs) {
    if (lhs.primary != rhs.primary) {
      return lhs.primary;
    }
    return lhs.device_path < rhs.device_path;
  });
  return std::move(enumeration.monitors);
}

auto get_monitor_by_device_path(std::string_view device_path)
    -> std::expected<MonitorInfo, std::string> {
  auto monitors = list_monitors();
  if (!monitors) {
    return std::unexpected{monitors.error()};
  }
  const auto selected_path = utils::string::FromUtf8(std::string(device_path));
  for (const auto& monitor : *monitors) {
    if (_wcsicmp(utils::string::FromUtf8(monitor.device_path).c_str(), selected_path.c_str()) ==
        0) {
      return monitor.info;
    }
  }
  return std::unexpected{"The selected display is not connected. Please select another display."};
}

auto ensure_monitor_fits_size(std::string_view device_path, int required_width, int required_height)
    -> std::expected<EnsureMonitorFitResult, std::string> {
  if (device_path.empty()) {
    return std::unexpected{"No virtual display selected."};
  }
  if (required_width <= 0 || required_height <= 0) {
    return std::unexpected{std::format("Invalid target size for virtual display: {}x{}",
                                       required_width, required_height)};
  }

  auto config = query_active_display_config();
  if (!config) {
    return std::unexpected{config.error()};
  }

  auto matched = find_path_by_device_path(*config, device_path);
  if (!matched) {
    return std::unexpected{matched.error()};
  }

  auto& path = config->paths[matched->path_index];
  auto& source_mode = config->modes[matched->source_mode_index].sourceMode;

  if (static_cast<int>(source_mode.width) >= required_width &&
      static_cast<int>(source_mode.height) >= required_height) {
    auto monitor_info = get_monitor_by_device_path(device_path);
    if (!monitor_info) {
      return std::unexpected{monitor_info.error()};
    }
    return EnsureMonitorFitResult{
        .monitor_info = *monitor_info,
        .mode_changed = false,
        .previous_mode = std::nullopt,
    };
  }

  DisplayModeSnapshot previous_mode{
      .device_path = std::string(device_path),
      .width = source_mode.width,
      .height = source_mode.height,
      .rotation = path.targetInfo.rotation,
      .position = source_mode.position,
      .refresh_rate = path.targetInfo.refreshRate,
  };

  struct ModeCandidate {
    UINT32 logical_width = 0;
    UINT32 logical_height = 0;
    DISPLAYCONFIG_ROTATION rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    UINT32 frequency = 60;
  };

  auto is_better_candidate = [](const ModeCandidate& lhs, const ModeCandidate& rhs) -> bool {
    const auto lhs_area = static_cast<std::uint64_t>(lhs.logical_width) *
                          static_cast<std::uint64_t>(lhs.logical_height);
    const auto rhs_area = static_cast<std::uint64_t>(rhs.logical_width) *
                          static_cast<std::uint64_t>(rhs.logical_height);
    if (lhs_area != rhs_area) {
      return lhs_area < rhs_area;
    }

    const bool lhs_native = lhs.rotation == DISPLAYCONFIG_ROTATION_IDENTITY;
    const bool rhs_native = rhs.rotation == DISPLAYCONFIG_ROTATION_IDENTITY;
    if (lhs_native != rhs_native) {
      return lhs_native;
    }

    // 优先选择 >= 60Hz 且最接近 60Hz 的刷新率，兼顾高分辨率稳定性与显存带宽。
    const bool lhs_at_least_60 = lhs.frequency >= 60;
    const bool rhs_at_least_60 = rhs.frequency >= 60;
    if (lhs_at_least_60 != rhs_at_least_60) {
      return lhs_at_least_60;
    }
    if (lhs_at_least_60) {
      return lhs.frequency < rhs.frequency;
    }
    return lhs.frequency > rhs.frequency;
  };

  std::optional<ModeCandidate> best;
  UINT32 max_reported_width = 0;
  UINT32 max_reported_height = 0;

  DEVMODEW dm{};
  dm.dmSize = sizeof(dm);
  for (DWORD mode_index = 0; EnumDisplaySettingsExW(matched->gdi_name.c_str(), mode_index, &dm, 0);
       ++mode_index) {
    if (dm.dmBitsPerPel != 32 || dm.dmPelsWidth == 0 || dm.dmPelsHeight == 0) {
      continue;
    }

    max_reported_width = std::max(max_reported_width, static_cast<UINT32>(dm.dmPelsWidth));
    max_reported_height = std::max(max_reported_height, static_cast<UINT32>(dm.dmPelsHeight));

    const UINT32 freq =
        dm.dmDisplayFrequency > 0 ? static_cast<UINT32>(dm.dmDisplayFrequency) : 60u;

    const std::array<ModeCandidate, 2> orientations = {
        ModeCandidate{
            .logical_width = static_cast<UINT32>(dm.dmPelsWidth),
            .logical_height = static_cast<UINT32>(dm.dmPelsHeight),
            .rotation = DISPLAYCONFIG_ROTATION_IDENTITY,
            .frequency = freq,
        },
        ModeCandidate{
            .logical_width = static_cast<UINT32>(dm.dmPelsHeight),
            .logical_height = static_cast<UINT32>(dm.dmPelsWidth),
            .rotation = DISPLAYCONFIG_ROTATION_ROTATE90,
            .frequency = freq,
        },
    };

    for (const auto& candidate : orientations) {
      if (static_cast<int>(candidate.logical_width) < required_width ||
          static_cast<int>(candidate.logical_height) < required_height) {
        continue;
      }
      if (!best || is_better_candidate(candidate, *best)) {
        best = candidate;
      }
    }
  }

  if (!best) {
    return std::unexpected{std::format(
        "Selected virtual display cannot fit {}x{} (max reported mode: {}x{}). Please add a "
        "larger resolution to your virtual display driver.",
        required_width, required_height, max_reported_width, max_reported_height)};
  }

  const POINTL new_position = compute_non_overlapping_position(
      *config, matched->source_mode_index, source_mode, best->logical_width, best->logical_height);

  source_mode.width = best->logical_width;
  source_mode.height = best->logical_height;
  source_mode.position = new_position;
  path.targetInfo.rotation = best->rotation;
  path.targetInfo.refreshRate = DISPLAYCONFIG_RATIONAL{best->frequency, 1};
  // 清空 target mode 索引，由 Windows 按新分辨率与旋转方向自动匹配驱动时序。
  path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;

  const LONG apply_result =
      SetDisplayConfig(static_cast<UINT32>(config->paths.size()), config->paths.data(),
                       static_cast<UINT32>(config->modes.size()), config->modes.data(),
                       SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (apply_result != ERROR_SUCCESS) {
    return std::unexpected{std::format("Failed to switch virtual display to {}x{} (error: {})",
                                       best->logical_width, best->logical_height, apply_result)};
  }

  Logger().info("Virtual display switched from {}x{} to {}x{} (rotation={}, pos=({},{}))",
                previous_mode.width, previous_mode.height, best->logical_width,
                best->logical_height, static_cast<int>(best->rotation), new_position.x,
                new_position.y);

  auto updated_monitor = get_monitor_by_device_path(device_path);
  if (!updated_monitor) {
    return std::unexpected{updated_monitor.error()};
  }

  return EnsureMonitorFitResult{
      .monitor_info = *updated_monitor,
      .mode_changed = true,
      .previous_mode = previous_mode,
  };
}

auto restore_monitor_mode(const DisplayModeSnapshot& snapshot) -> std::expected<void, std::string> {
  if (snapshot.device_path.empty() || snapshot.width == 0 || snapshot.height == 0) {
    return {};
  }

  auto config = query_active_display_config();
  if (!config) {
    return std::unexpected{config.error()};
  }

  auto matched = find_path_by_device_path(*config, snapshot.device_path);
  if (!matched) {
    return std::unexpected{matched.error()};
  }

  auto& path = config->paths[matched->path_index];
  auto& source_mode = config->modes[matched->source_mode_index].sourceMode;

  source_mode.width = snapshot.width;
  source_mode.height = snapshot.height;
  source_mode.position = snapshot.position;
  path.targetInfo.rotation = snapshot.rotation;
  path.targetInfo.refreshRate = snapshot.refresh_rate;
  path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;

  const LONG apply_result =
      SetDisplayConfig(static_cast<UINT32>(config->paths.size()), config->paths.data(),
                       static_cast<UINT32>(config->modes.size()), config->modes.data(),
                       SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (apply_result != ERROR_SUCCESS) {
    return std::unexpected{std::format("Failed to restore virtual display to {}x{} (error: {})",
                                       snapshot.width, snapshot.height, apply_result)};
  }

  Logger().info("Virtual display restored to {}x{} (rotation={}, pos=({},{}))", snapshot.width,
                snapshot.height, static_cast<int>(snapshot.rotation), snapshot.position.x,
                snapshot.position.y);
  return {};
}

auto get_monitor_for_window(HWND hwnd) -> std::expected<MonitorInfo, std::string> {
  if (!hwnd || !IsWindow(hwnd)) {
    return std::unexpected{"Invalid target window for monitor lookup."};
  }

  return query_monitor_info(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
}

auto get_primary_monitor() -> std::expected<MonitorInfo, std::string> {
  // Windows 主显示器包含虚拟桌面原点。
  const auto monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  if (!monitor) {
    return std::unexpected{"Failed to resolve primary display monitor."};
  }

  return query_monitor_info(monitor);
}

auto get_monitor_effective_dpi(HMONITOR monitor) -> UINT {
  if (!monitor) {
    return 0;
  }

  UINT dpi_x = 0;
  UINT dpi_y = 0;
  if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y))) {
    return 0;
  }

  return dpi_x;
}

auto get_working_monitor(HWND anchor_hwnd, bool anchor_visible)
    -> std::expected<MonitorInfo, std::string> {
  if (anchor_visible && anchor_hwnd && IsWindow(anchor_hwnd)) {
    return get_monitor_for_window(anchor_hwnd);
  }

  return get_primary_monitor();
}

}  // namespace utils::display
