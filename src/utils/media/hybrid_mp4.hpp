#pragma once

#include "vendor/std.hpp"

namespace utils::media::hybrid_mp4 {

// 可选 HDR10 静态元数据（MP4 容器级 mdcv + clli Box，单位符合 ISO/IEC 14496-12 / SMPTE ST 2086）
struct HdrStaticMetadata {
  std::uint16_t max_content_light_level = 1000;        // MaxCLL（nits）
  std::uint16_t max_frame_average_light_level = 1000;  // MaxFALL（nits）
  std::uint32_t max_mastering_luminance = 1000;        // 母版峰值亮度（nits，上限 10000）
  std::uint32_t min_mastering_luminance = 0;           // 母版最低亮度（0.0001 nits）
};

// MF 必须先关闭文件。追加完整索引并最后改头，音视频数据保持原位，不重编码、不改文件名。
// 重建 CTS 与 edit 的共同时间映射，保留轨道间起点差及已有 edit 的有效时长。
// 普通 I/O 失败会尝试还原当次修改；不提供跨进程提交恢复。
auto finalize(const std::filesystem::path& path,
              std::optional<HdrStaticMetadata> hdr = std::nullopt)
    -> std::expected<void, std::string>;

}  // namespace utils::media::hybrid_mp4
