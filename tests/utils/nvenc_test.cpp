#include "vendor/std.hpp"

#include "vendor/doctest.hpp"

#include "utils/media/nvenc.hpp"

TEST_CASE("NVENC VBR quality maps monotonically into practical 8.8 CQ range") {
  using utils::media::nvenc::map_vbr_quality_to_cq_fixed88;

  const auto [q0_int, q0_lsb] = map_vbr_quality_to_cq_fixed88(0);
  CHECK(q0_int == 47);
  CHECK(q0_lsb == 0);

  const auto [q80_int, q80_lsb] = map_vbr_quality_to_cq_fixed88(80);
  CHECK(q80_int == 23);
  CHECK(q80_lsb == 0);

  const auto [q100_int, q100_lsb] = map_vbr_quality_to_cq_fixed88(100);
  CHECK(q100_int == 17);
  CHECK(q100_lsb == 0);

  // 全量 0..100 单调非递增且永不输出 0（NVENC 自动模式）
  std::uint16_t prev_fixed88 = (std::uint16_t{q0_int} << 8) | q0_lsb;
  for (std::uint32_t q = 1; q <= 100; ++q) {
    const auto [cq_int, cq_lsb] = map_vbr_quality_to_cq_fixed88(q);
    const std::uint16_t fixed88 = (std::uint16_t{cq_int} << 8) | cq_lsb;
    CHECK(fixed88 > 0);
    CHECK(fixed88 <= prev_fixed88);
    prev_fixed88 = fixed88;
  }

  // 超界输入被安全钳制到最高质量档，绝不输出 0（NVENC 自动模式）
  const auto [q150_int, q150_lsb] = map_vbr_quality_to_cq_fixed88(150);
  CHECK(q150_int == 17);
  CHECK(q150_lsb == 0);
}

TEST_CASE("NVENC open classifies non-NVIDIA adapter and invalid HDR codec as unsupported") {
  using namespace utils::media::nvenc;

  // 使用哨兵指针验证前置条件判定不会触碰 D3D11 设备或加载 nvEncodeAPI64.dll
  auto* dummy_device = reinterpret_cast<ID3D11Device*>(static_cast<std::uintptr_t>(0x1000));
  auto* dummy_texture = reinterpret_cast<ID3D11Texture2D*>(static_cast<std::uintptr_t>(0x2000));
  const std::array<ID3D11Texture2D*, 1> textures{dummy_texture};

  EncodeConfig config;
  config.codec = Codec::H265;
  config.width = 1920;
  config.height = 1080;
  config.fps = 60;

  DXGI_ADAPTER_DESC intel_desc{};
  intel_desc.VendorId = 0x8086;
  auto intel_result = open(dummy_device, intel_desc, config, textures);
  REQUIRE_FALSE(intel_result.has_value());
  CHECK(intel_result.error().kind == OpenFailureKind::Unsupported);

  DXGI_ADAPTER_DESC nv_desc{};
  nv_desc.VendorId = 0x10DE;
  EncodeConfig hdr_h264 = config;
  hdr_h264.codec = Codec::H264;
  hdr_h264.enable_hdr = true;
  auto hdr_h264_result = open(dummy_device, nv_desc, hdr_h264, textures);
  REQUIRE_FALSE(hdr_h264_result.has_value());
  CHECK(hdr_h264_result.error().kind == OpenFailureKind::Unsupported);
}
