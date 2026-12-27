#include "utils/graphics/hdr.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/dxgi1_6.hpp"

#include "utils/logger/logger.hpp"

namespace utils::graphics::hdr {

namespace detail {

// Windows 桌面 HDR 常用该 DXGI 色彩空间枚举值表示「HDR 正在驱动该输出」。
auto is_hdr_color_space(DXGI_COLOR_SPACE_TYPE color_space) -> bool {
  return color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

constexpr float kDefaultSdrWhiteLevelNits = 203.0f;

// DXGI 偶发返回无效值；回落到 1000 nit，并夹在 lib/显示堆栈常见范围内。
auto sanitize_peak_luminance(float nits) -> float {
  if (!std::isfinite(nits) || nits <= 0.0f) {
    return 1000.0f;
  }
  return std::clamp(nits, 203.0f, 10000.0f);
}

// 通过 DisplayConfig 读取指定显示器当前的 Windows「SDR 内容亮度」（单位 1/1000 * 80 nit）。
auto query_sdr_white_level_nits(HMONITOR target_monitor) -> float {
  MONITORINFOEXW monitor_info{};
  monitor_info.cbSize = sizeof(monitor_info);
  if (!GetMonitorInfoW(target_monitor, &monitor_info)) {
    return kDefaultSdrWhiteLevelNits;
  }

  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG status = ERROR_SUCCESS;
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
    if (status != ERROR_SUCCESS || path_count == 0) {
      return kDefaultSdrWhiteLevelNits;
    }

    paths.resize(path_count);
    modes.resize(mode_count);
    status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
                                modes.data(), nullptr);
    if (status == ERROR_SUCCESS) {
      paths.resize(path_count);
      break;
    }
    if (status != ERROR_INSUFFICIENT_BUFFER) {
      return kDefaultSdrWhiteLevelNits;
    }
  }

  if (status != ERROR_SUCCESS) {
    return kDefaultSdrWhiteLevelNits;
  }

  for (const auto& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name{};
    source_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source_name.header.size = sizeof(source_name);
    source_name.header.adapterId = path.sourceInfo.adapterId;
    source_name.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source_name.header) != ERROR_SUCCESS) {
      continue;
    }

    if (std::wcscmp(source_name.viewGdiDeviceName, monitor_info.szDevice) != 0) {
      continue;
    }

    DISPLAYCONFIG_SDR_WHITE_LEVEL white_level{};
    white_level.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    white_level.header.size = sizeof(white_level);
    white_level.header.adapterId = path.targetInfo.adapterId;
    white_level.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&white_level.header) != ERROR_SUCCESS ||
        white_level.SDRWhiteLevel == 0) {
      return kDefaultSdrWhiteLevelNits;
    }

    const float nits = (static_cast<float>(white_level.SDRWhiteLevel) / 1000.0f) * 80.0f;
    if (!std::isfinite(nits) || nits <= 0.0f) {
      return kDefaultSdrWhiteLevelNits;
    }
    return std::clamp(nits, 80.0f, 480.0f);
  }

  return kDefaultSdrWhiteLevelNits;
}

auto make_info_from_output_desc(const DXGI_OUTPUT_DESC1& desc, HMONITOR target_monitor)
    -> HdrMonitorInfo {
  const bool hdr_active = is_hdr_color_space(desc.ColorSpace);
  const float max_luminance_nits = sanitize_peak_luminance(desc.MaxLuminance);
  const float sdr_white_level_nits =
      hdr_active ? query_sdr_white_level_nits(target_monitor) : kDefaultSdrWhiteLevelNits;
  const float hdr_headroom =
      hdr_active ? std::clamp(max_luminance_nits / sdr_white_level_nits, 1.0f, 16.0f) : 1.0f;

  return HdrMonitorInfo{
      .hdr_active = hdr_active,
      .max_luminance_nits = max_luminance_nits,
      .sdr_white_level_nits = sdr_white_level_nits,
      .hdr_headroom = hdr_headroom,
  };
}

}  // namespace detail

// 通过 HWND → HMONITOR，在 DXGI 适配器/输出枚举中找到对应输出，再读 IDXGIOutput6::GetDesc1。
auto query_monitor_hdr_info(HWND target_window) -> std::expected<HdrMonitorInfo, std::string> {
  if (!target_window || !IsWindow(target_window)) {
    return std::unexpected("Target window is invalid");
  }

  HMONITOR target_monitor = MonitorFromWindow(target_window, MONITOR_DEFAULTTONEAREST);
  if (!target_monitor) {
    return std::unexpected("Failed to resolve target monitor");
  }

  // 全局 DXGI 工厂：枚举所有 GPU 及其物理输出，直至 Monitor 句柄匹配。
  wil::com_ptr<IDXGIFactory1> factory;
  HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.put()));
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create DXGI factory, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }

  for (UINT adapter_index = 0;; ++adapter_index) {
    wil::com_ptr<IDXGIAdapter1> adapter;
    hr = factory->EnumAdapters1(adapter_index, adapter.put());
    if (hr == DXGI_ERROR_NOT_FOUND) {
      break;
    }
    if (FAILED(hr)) {
      Logger().warn("Failed to enumerate DXGI adapter {}, HRESULT: 0x{:08X}", adapter_index,
                    static_cast<unsigned int>(hr));
      continue;
    }

    for (UINT output_index = 0;; ++output_index) {
      wil::com_ptr<IDXGIOutput> output;
      hr = adapter->EnumOutputs(output_index, output.put());
      if (hr == DXGI_ERROR_NOT_FOUND) {
        break;
      }
      if (FAILED(hr)) {
        Logger().warn("Failed to enumerate DXGI output {}:{}, HRESULT: 0x{:08X}", adapter_index,
                      output_index, static_cast<unsigned int>(hr));
        continue;
      }

      DXGI_OUTPUT_DESC output_desc{};
      hr = output->GetDesc(&output_desc);
      if (FAILED(hr) || output_desc.Monitor != target_monitor) {
        continue;
      }

      // HDR 静态元数据（峰值亮度、色彩空间）在 DXGI 1.6 的 Output6 接口里。
      wil::com_ptr<IDXGIOutput6> output6;
      hr = output->QueryInterface(IID_PPV_ARGS(output6.put()));
      if (FAILED(hr) || !output6) {
        return std::unexpected("Matched DXGI output does not expose IDXGIOutput6");
      }

      DXGI_OUTPUT_DESC1 output_desc1{};
      hr = output6->GetDesc1(&output_desc1);
      if (FAILED(hr)) {
        return std::unexpected(
            std::format("Failed to query DXGI output HDR description, HRESULT: 0x{:08X}",
                        static_cast<unsigned int>(hr)));
      }

      return detail::make_info_from_output_desc(output_desc1, target_monitor);
    }
  }

  return std::unexpected("Failed to match target monitor to a DXGI output");
}

}  // namespace utils::graphics::hdr
