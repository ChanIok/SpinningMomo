#include "features/screenshot/hdr_encoder.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "utils/graphics/d3d.hpp"
#include "utils/logger/logger.hpp"

namespace features::screenshot::hdr_encoder {

namespace gpu_preprocess {

constexpr std::uint32_t kThreadGroupSizeX = 16;
constexpr std::uint32_t kThreadGroupSizeY = 16;
constexpr std::uint32_t kReductionThreadCount = 256;
constexpr std::uint32_t kBaseBytesPerPixel = 4;
constexpr std::uint32_t kGainMapBytesPerPixel = 4;
constexpr std::uint32_t kGainLog2ElementBytes = 16;
constexpr std::uint32_t kTileMinMaxElementBytes = 8;

// WGC 不提供游戏的纸白元数据，采用 HDR 参考白，不以拍摄显示器的峰值决定底图曝光。
constexpr float kReferenceWhiteNits = 203.0f;
constexpr float kMaxHdrNits = 10000.0f;
constexpr float kHighlightThresholdNits = kReferenceWhiteNits * 1.02f;
constexpr std::uint32_t kHistogramBinCount = 512;
constexpr std::uint32_t kMinHighlightSamples = 8;
constexpr double kContentPeakPercentile = 0.999;
constexpr float kPeakMargin = 1.05f;
const float kBinsPerStop = kHistogramBinCount / std::log2(kMaxHdrNits / kHighlightThresholdNits);

constexpr float kGainMapGamma = 1.0f;
constexpr float kGainMapMinClamp = -14.3f;
constexpr float kGainMapMaxClamp = 15.6f;
constexpr float kGainMapMinRange = 0.1f;

struct HistogramConstants {
  std::uint32_t width;
  std::uint32_t height;
  float threshold_nits = kHighlightThresholdNits;
  float bins_per_stop = kBinsPerStop;
};

struct ToneMapConstants {
  float reference_white_nits = kReferenceWhiteNits;
  float input_maximum;
  float output_white;
  float _padding = 0.0f;
  float xa;
  float xb;
  float ya;
  float yb;
};

struct GainComputeConstants {
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t groups_x;
  float reference_white_nits = kReferenceWhiteNits;
};

struct ReduceConstants {
  std::uint32_t element_count = 0;
  std::uint32_t _padding0 = 0;
  std::uint32_t _padding1 = 0;
  std::uint32_t _padding2 = 0;
};

struct GainQuantizeConstants {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  float min_gain_log2 = 0.0f;
  float max_gain_log2 = 0.0f;
  float gamma = kGainMapGamma;
  float _padding0 = 0.0f;
  float _padding1 = 0.0f;
  float _padding2 = 0.0f;
};

struct StructuredBuffer {
  // structured buffer 读回后天然是紧排数组，不必处理 texture row pitch。
  wil::com_ptr<ID3D11Buffer> buffer;
  wil::com_ptr<ID3D11ShaderResourceView> srv;
  wil::com_ptr<ID3D11UnorderedAccessView> uav;
  std::uint32_t element_count = 0;
  std::uint32_t element_size = 0;
};

struct GainComputeOutputs {
  StructuredBuffer gain_log2_rgb_buffer;
  StructuredBuffer tile_minmax_buffer;
};

struct FloatMinMax {
  float min_value = 0.0f;
  float max_value = 0.0f;
};

// 三个 pass 使用同一张 FP16 纹理。Windows 线性 scRGB 的 1.0 对应 80 nit。
const std::string kHdrSource = R"(
Texture2D<float4> gSource : register(t0);

float3 load_nits(uint2 pixel) {
    float3 rgb = gSource.Load(int3(pixel, 0)).rgb;
    return 80.0f * float3(isfinite(rgb.r) ? max(rgb.r, 0.0f) : 0.0f,
                          isfinite(rgb.g) ? max(rgb.g, 0.0f) : 0.0f,
                          isfinite(rgb.b) ? max(rgb.b, 0.0f) : 0.0f);
}

// 只用 Rec.2020 MaxRGB 决定统一增益，底图仍为 sRGB / BT.709。
float rec2020_max(float3 rgb) {
    float r = dot(rgb, float3(0.6274039f, 0.3292830f, 0.0433131f));
    float g = dot(rgb, float3(0.0690973f, 0.9195404f, 0.0113623f));
    float b = dot(rgb, float3(0.0163914f, 0.0880133f, 0.8955953f));
    return max(r, max(g, b));
}
)";

const std::string kHistogramComputeShader = kHdrSource + R"(
RWStructuredBuffer<uint> gHistogram : register(u0);

cbuffer HistogramConstants : register(b0) {
    uint gWidth;
    uint gHeight;
    float gThresholdNits;
    float gBinsPerStop;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= gWidth || id.y >= gHeight) return;

    float peak = rec2020_max(load_nits(id.xy));
    if (peak <= gThresholdNits) return;

    uint count, stride;
    gHistogram.GetDimensions(count, stride);
    uint bin = (uint)(log2(peak / gThresholdNits) * gBinsPerStop);
    InterlockedAdd(gHistogram[min(bin, count - 1u)], 1u);
}
)";

const std::string kToneMapComputeShader = kHdrSource + R"(
RWStructuredBuffer<uint> gBasePixels : register(u0);

cbuffer ToneMapConstants : register(b0) {
    float gReferenceWhiteNits;
    float gInputMaximum;
    float gOutputWhite;
    float gPadding;
    float gXa;
    float gXb;
    float gYa;
    float gYb;
};

float tone_map_gain(float x) {
    if (x <= 1.0f) return gOutputWhite;
    if (x >= gInputMaximum) return 1.0f / x;

    // 解 x(t) = 1 + xb*t + xa*t²。用有理化的正根避免接近纸白时相减损失精度。
    float dx = x - 1.0f;
    float discriminant = max(0.0f, gXb * gXb + 4.0f * gXa * dx);
    float t = saturate(2.0f * dx / (gXb + sqrt(discriminant)));
    return (gOutputWhite + t * (gYb + t * gYa)) / x;
}

uint srgb_byte(float value) {
    value = saturate(value);
    float srgb = value <= 0.0031308f ? 12.92f * value
                                     : 1.055f * pow(value, 1.0f / 2.4f) - 0.055f;
    return (uint)floor(srgb * 255.0f + 0.5f);
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint width, height;
    gSource.GetDimensions(width, height);
    if (id.x >= width || id.y >= height) return;

    float3 rgb = load_nits(id.xy) / gReferenceWhiteNits;
    rgb *= tone_map_gain(rec2020_max(rgb));
    gBasePixels[id.y * width + id.x] = 0xff000000u | (srgb_byte(rgb.r) << 16)
                                      | (srgb_byte(rgb.g) << 8) | srgb_byte(rgb.b);
}
)";

const std::string kGainComputeShader = kHdrSource + R"(
StructuredBuffer<uint> gBasePixels : register(t1);
RWStructuredBuffer<float4> gGainLog2Rgb : register(u0);
RWStructuredBuffer<float2> gTileMinMax : register(u1);

cbuffer GainComputeConstants : register(b0) {
    uint gWidth;
    uint gHeight;
    uint gGroupsX;
    float gReferenceWhiteNits;
};

groupshared float gMinR[256];
groupshared float gMinG[256];
groupshared float gMinB[256];
groupshared float gMaxR[256];
groupshared float gMaxG[256];
groupshared float gMaxB[256];

float srgb_inverse_oetf(float value) {
    value = clamp(value, 0.0f, 1.0f);
    if (value <= 0.04045f) {
        return value / 12.92f;
    }
    return pow((value + 0.055f) / 1.055f, 2.4f);
}

float compute_gain_log2(float sdr_nits, float hdr_nits) {
    float gain = log2((hdr_nits + 1e-7f) / (sdr_nits + 1e-7f));
    if (sdr_nits < 2.0f / 255.0f) {
        gain = min(gain, 2.3f);
    }
    return gain;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID,
          uint3 groupThreadId : SV_GroupThreadID,
          uint3 groupId : SV_GroupID) {
    uint localIndex = groupThreadId.y * 16u + groupThreadId.x;
    bool inBounds = dispatchThreadId.x < gWidth && dispatchThreadId.y < gHeight;

    float3 gain = float3(0.0f, 0.0f, 0.0f);
    float3 localMin = float3(3.402823466e+38f, 3.402823466e+38f, 3.402823466e+38f);
    float3 localMax = float3(-3.402823466e+38f, -3.402823466e+38f, -3.402823466e+38f);

    if (inBounds) {
        uint pixelIndex = dispatchThreadId.y * gWidth + dispatchThreadId.x;

        uint basePacked = gBasePixels[pixelIndex];
        float sdrB = srgb_inverse_oetf((float)(basePacked & 0xFFu) / 255.0f);
        float sdrG = srgb_inverse_oetf((float)((basePacked >> 8) & 0xFFu) / 255.0f);
        float sdrR = srgb_inverse_oetf((float)((basePacked >> 16) & 0xFFu) / 255.0f);

        // 增益相对于实际量化的 SDR 底图计算，HDR 直接读取原片，不再中途量化到 half。
        float3 hdrNits = min(load_nits(dispatchThreadId.xy), 10000.0f);
        gain.r = compute_gain_log2(sdrR * gReferenceWhiteNits, hdrNits.r);
        gain.g = compute_gain_log2(sdrG * gReferenceWhiteNits, hdrNits.g);
        gain.b = compute_gain_log2(sdrB * gReferenceWhiteNits, hdrNits.b);

        gGainLog2Rgb[pixelIndex] = float4(gain, 0.0f);
        localMin = gain;
        localMax = gain;
    }

    gMinR[localIndex] = localMin.r;
    gMinG[localIndex] = localMin.g;
    gMinB[localIndex] = localMin.b;
    gMaxR[localIndex] = localMax.r;
    gMaxG[localIndex] = localMax.g;
    gMaxB[localIndex] = localMax.b;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (localIndex < stride) {
            uint other = localIndex + stride;
            gMinR[localIndex] = min(gMinR[localIndex], gMinR[other]);
            gMinG[localIndex] = min(gMinG[localIndex], gMinG[other]);
            gMinB[localIndex] = min(gMinB[localIndex], gMinB[other]);
            gMaxR[localIndex] = max(gMaxR[localIndex], gMaxR[other]);
            gMaxG[localIndex] = max(gMaxG[localIndex], gMaxG[other]);
            gMaxB[localIndex] = max(gMaxB[localIndex], gMaxB[other]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (localIndex == 0u) {
        uint tileIndex = groupId.y * gGroupsX + groupId.x;
        float tileMin = min(gMinR[0], min(gMinG[0], gMinB[0]));
        float tileMax = max(gMaxR[0], max(gMaxG[0], gMaxB[0]));
        gTileMinMax[tileIndex] = float2(tileMin, tileMax);
    }
}
)";

const std::string kReduceFloat2MinMaxComputeShader = R"(
StructuredBuffer<float2> gInput : register(t0);
RWStructuredBuffer<float2> gOutput : register(u0);

cbuffer ReduceConstants : register(b0) {
    uint gElementCount;
    uint gPadding0;
    uint gPadding1;
    uint gPadding2;
};

groupshared float gSharedMin[256];
groupshared float gSharedMax[256];

[numthreads(256, 1, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID,
          uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint index = dispatchThreadId.x;
    float2 value = index < gElementCount
        ? gInput[index]
        : float2(3.402823466e+38F, -3.402823466e+38F);

    gSharedMin[groupThreadId.x] = value.x;
    gSharedMax[groupThreadId.x] = value.y;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 128; stride > 0; stride >>= 1) {
        if (groupThreadId.x < stride) {
            gSharedMin[groupThreadId.x] = min(gSharedMin[groupThreadId.x],
                                              gSharedMin[groupThreadId.x + stride]);
            gSharedMax[groupThreadId.x] = max(gSharedMax[groupThreadId.x],
                                              gSharedMax[groupThreadId.x + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (groupThreadId.x == 0) {
        gOutput[groupId.x] = float2(gSharedMin[0], gSharedMax[0]);
    }
}
)";

const std::string kGainQuantizeShader = R"(
StructuredBuffer<float4> gGainLog2Rgb : register(t0);
RWStructuredBuffer<uint> gGainMapPixels : register(u0);

cbuffer GainQuantizeConstants : register(b0) {
    uint gWidth;
    uint gHeight;
    float gMinGainLog2;
    float gMaxGainLog2;
    float gGamma;
    float gPadding0;
    float gPadding1;
    float gPadding2;
};

uint affine_map_gain(float gain_log2) {
    float mapped = clamp((gain_log2 - gMinGainLog2) / (gMaxGainLog2 - gMinGainLog2), 0.0f, 1.0f);
    if (gGamma != 1.0f) {
        mapped = pow(mapped, gGamma);
    }
    return (uint)clamp(floor(mapped * 255.0f + 0.5f), 0.0f, 255.0f);
}

uint pack_bgra8(uint b, uint g, uint r, uint a) {
    return (b & 0xFFu) | ((g & 0xFFu) << 8) | ((r & 0xFFu) << 16) | ((a & 0xFFu) << 24);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID) {
    if (dispatchThreadId.x >= gWidth || dispatchThreadId.y >= gHeight) {
        return;
    }

    uint pixelIndex = dispatchThreadId.y * gWidth + dispatchThreadId.x;
    float3 gain = gGainLog2Rgb[pixelIndex].xyz;
    uint r = affine_map_gain(gain.x);
    uint g = affine_map_gain(gain.y);
    uint b = affine_map_gain(gain.z);
    gGainMapPixels[pixelIndex] = pack_bgra8(b, g, r, 255u);
}
)";

auto elapsed_ms(std::chrono::steady_clock::time_point start) -> long long {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                               start)
      .count();
}

auto compute_content_peak_nits(const std::vector<std::uint32_t>& histogram) -> float {
  // 只在高光内部取分位，避免夜景中的光源被大量暗像素淹没。
  const auto samples = std::accumulate(histogram.begin(), histogram.end(), std::uint64_t{0});
  if (samples < kMinHighlightSamples) {
    return kReferenceWhiteNits;
  }

  const auto rank =
      static_cast<std::uint64_t>(std::ceil(static_cast<double>(samples) * kContentPeakPercentile));
  std::uint64_t cumulative = 0;
  for (std::size_t i = 0; i < histogram.size(); ++i) {
    cumulative += histogram[i];
    if (cumulative >= rank) {
      const float upper =
          kHighlightThresholdNits * std::exp2(static_cast<float>(i + 1) / kBinsPerStop);
      return std::min(upper * kPeakMargin, kMaxHdrNits);
    }
  }
  return kMaxHdrNits;
}

// SMPTE ST 2094-50 附录 C：RWTMO 的 SDR 目标（输出 headroom 为 0）。
// 参考白以下保持线性比例，以上用相切的二次贝塞尔曲线连接到内容峰值。
auto make_tone_map_constants(float peak_nits) -> ToneMapConstants {
  constexpr float kKappa = 0.65f;
  const float input_max = peak_nits / kReferenceWhiteNits;
  const float reference_headroom = std::log2(1000.0f / kReferenceWhiteNits);
  const float compression = std::min(std::log2(input_max) / reference_headroom, 1.0f);
  const float white = 1.0f - 0.5f * compression;
  const float mid_x = (1.0f - kKappa) + kKappa / white;
  const float mid_y = (1.0f - kKappa) * white + kKappa;
  return {
      .input_maximum = input_max,
      .output_white = white,
      .xa = 1.0f - 2.0f * mid_x + input_max,
      .xb = 2.0f * (mid_x - 1.0f),
      .ya = white - 2.0f * mid_y + 1.0f,
      .yb = 2.0f * (mid_y - white),
  };
}

auto create_compute_shader(ID3D11Device* device, const std::string& shader_code,
                           std::string_view name)
    -> std::expected<wil::com_ptr<ID3D11ComputeShader>, std::string> {
  if (!device) {
    return std::unexpected("D3D device is null");
  }

  auto blob_result = utils::graphics::d3d::compile_shader(shader_code, "main", "cs_5_0");
  if (!blob_result) {
    return std::unexpected(
        std::format("Failed to compile {} compute shader: {}", name, blob_result.error()));
  }

  wil::com_ptr<ID3D11ComputeShader> shader;
  HRESULT hr =
      device->CreateComputeShader(blob_result->get()->GetBufferPointer(),
                                  blob_result->get()->GetBufferSize(), nullptr, shader.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create {} compute shader, HRESULT: 0x{:08X}",
                                       name, static_cast<unsigned int>(hr)));
  }
  return shader;
}

// 整组创建成功后才交给截图设备复用，避免某个 pass 编译失败留下半初始化状态。
auto create_shader_resources(ID3D11Device* device)
    -> std::expected<HdrShaderResources, std::string> {
  HdrShaderResources shaders;
  struct Pass {
    const std::string& source;
    std::string_view name;
    wil::com_ptr<ID3D11ComputeShader>& shader;
  };
  const Pass passes[] = {
      {kHistogramComputeShader, "HDR histogram", shaders.histogram},
      {kToneMapComputeShader, "HDR RWTMO", shaders.tone_map},
      {kGainComputeShader, "HDR gain compute", shaders.gain_compute},
      {kReduceFloat2MinMaxComputeShader, "HDR gain tile reduce", shaders.gain_reduce},
      {kGainQuantizeShader, "HDR gain quantize", shaders.gain_quantize},
  };
  for (const auto& pass : passes) {
    auto result = create_compute_shader(device, pass.source, pass.name);
    if (!result) {
      return std::unexpected(result.error());
    }
    pass.shader = std::move(result.value());
  }
  return shaders;
}

template <typename Constants>
auto create_constant_buffer(ID3D11Device* device, const Constants& constants)
    -> std::expected<wil::com_ptr<ID3D11Buffer>, std::string> {
  static_assert(sizeof(Constants) % 16 == 0);
  if (!device) {
    return std::unexpected("D3D device is null");
  }

  D3D11_BUFFER_DESC desc{};
  desc.ByteWidth = static_cast<UINT>(sizeof(Constants));
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = &constants;

  wil::com_ptr<ID3D11Buffer> buffer;
  HRESULT hr = device->CreateBuffer(&desc, &data, buffer.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create HDR constant buffer, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }
  return buffer;
}

auto create_source_srv(ID3D11Device* device, ID3D11Texture2D* texture)
    -> std::expected<wil::com_ptr<ID3D11ShaderResourceView>, std::string> {
  if (!device || !texture) {
    return std::unexpected("Invalid D3D source texture");
  }

  D3D11_TEXTURE2D_DESC texture_desc{};
  texture->GetDesc(&texture_desc);

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
  srv_desc.Format = texture_desc.Format;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv_desc.Texture2D.MostDetailedMip = 0;
  srv_desc.Texture2D.MipLevels = 1;

  wil::com_ptr<ID3D11ShaderResourceView> srv;
  HRESULT hr = device->CreateShaderResourceView(texture, &srv_desc, srv.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create HDR source SRV, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }
  return srv;
}

auto create_structured_buffer(ID3D11Device* device, std::uint32_t element_count,
                              std::uint32_t element_size, bool need_uav, bool need_srv,
                              std::string_view name)
    -> std::expected<StructuredBuffer, std::string> {
  if (!device) {
    return std::unexpected("D3D device is null");
  }
  if (element_count == 0 || element_size == 0) {
    return std::unexpected(std::format("{} buffer size is empty", name));
  }

  auto byte_width_u64 = static_cast<std::uint64_t>(element_count) * element_size;
  if (byte_width_u64 > std::numeric_limits<UINT>::max()) {
    return std::unexpected(std::format("{} buffer is too large", name));
  }

  D3D11_BUFFER_DESC buffer_desc{};
  buffer_desc.ByteWidth = static_cast<UINT>(byte_width_u64);
  buffer_desc.Usage = D3D11_USAGE_DEFAULT;
  buffer_desc.BindFlags =
      (need_uav ? D3D11_BIND_UNORDERED_ACCESS : 0) | (need_srv ? D3D11_BIND_SHADER_RESOURCE : 0);
  buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  buffer_desc.StructureByteStride = element_size;

  StructuredBuffer result;
  result.element_count = element_count;
  result.element_size = element_size;

  HRESULT hr = device->CreateBuffer(&buffer_desc, nullptr, result.buffer.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create {} buffer, HRESULT: 0x{:08X}", name,
                                       static_cast<unsigned int>(hr)));
  }

  if (need_uav) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
    uav_desc.Format = DXGI_FORMAT_UNKNOWN;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.FirstElement = 0;
    uav_desc.Buffer.NumElements = element_count;

    hr = device->CreateUnorderedAccessView(result.buffer.get(), &uav_desc, result.uav.put());
    if (FAILED(hr)) {
      return std::unexpected(std::format("Failed to create {} UAV, HRESULT: 0x{:08X}", name,
                                         static_cast<unsigned int>(hr)));
    }
  }

  if (need_srv) {
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_UNKNOWN;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv_desc.Buffer.FirstElement = 0;
    srv_desc.Buffer.NumElements = element_count;

    hr = device->CreateShaderResourceView(result.buffer.get(), &srv_desc, result.srv.put());
    if (FAILED(hr)) {
      return std::unexpected(std::format("Failed to create {} SRV, HRESULT: 0x{:08X}", name,
                                         static_cast<unsigned int>(hr)));
    }
  }

  return result;
}

auto read_buffer_bytes(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Buffer* source,
                       std::size_t byte_count)
    -> std::expected<std::vector<std::uint8_t>, std::string> {
  if (!device || !context || !source) {
    return std::unexpected("Invalid D3D buffer readback arguments");
  }
  if (byte_count > std::numeric_limits<UINT>::max()) {
    return std::unexpected("Readback buffer is too large");
  }

  D3D11_BUFFER_DESC source_desc{};
  source->GetDesc(&source_desc);
  if (byte_count > source_desc.ByteWidth) {
    return std::unexpected("Readback size exceeds source buffer size");
  }

  D3D11_BUFFER_DESC staging_desc = source_desc;
  staging_desc.Usage = D3D11_USAGE_STAGING;
  staging_desc.BindFlags = 0;
  staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  staging_desc.MiscFlags = 0;
  staging_desc.StructureByteStride = 0;

  wil::com_ptr<ID3D11Buffer> staging;
  HRESULT hr = device->CreateBuffer(&staging_desc, nullptr, staging.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create HDR readback buffer, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }

  context->CopyResource(staging.get(), source);

  D3D11_MAPPED_SUBRESOURCE mapped{};
  hr = context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to map HDR readback buffer, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }
  auto unmap_on_exit = wil::scope_exit([&] { context->Unmap(staging.get(), 0); });

  std::vector<std::uint8_t> bytes(byte_count);
  std::memcpy(bytes.data(), mapped.pData, byte_count);
  return bytes;
}

template <typename Value>
auto read_buffer_values(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Buffer* source,
                        std::size_t value_count) -> std::expected<std::vector<Value>, std::string> {
  if (value_count > std::numeric_limits<std::size_t>::max() / sizeof(Value)) {
    return std::unexpected("Readback value count is too large");
  }

  auto bytes_result = read_buffer_bytes(device, context, source, value_count * sizeof(Value));
  if (!bytes_result) {
    return std::unexpected(bytes_result.error());
  }

  std::vector<Value> values(value_count);
  std::memcpy(values.data(), bytes_result->data(), bytes_result->size());
  return values;
}

auto clear_compute_bindings(ID3D11DeviceContext* context) -> void {
  ID3D11ShaderResourceView* null_srvs[] = {nullptr, nullptr, nullptr};
  ID3D11UnorderedAccessView* null_uavs[] = {nullptr, nullptr, nullptr};
  ID3D11Buffer* null_cbs[] = {nullptr};
  context->CSSetShaderResources(0, 3, null_srvs);
  context->CSSetUnorderedAccessViews(0, 3, null_uavs, nullptr);
  context->CSSetConstantBuffers(0, 1, null_cbs);
  context->CSSetShader(nullptr, nullptr, 0);
}

auto dispatch_histogram(ID3D11Device* device, ID3D11DeviceContext* context,
                        ID3D11ComputeShader* shader, ID3D11ShaderResourceView* source_srv,
                        std::uint32_t width, std::uint32_t height)
    -> std::expected<StructuredBuffer, std::string> {
  auto histogram_buffer_result = create_structured_buffer(
      device, kHistogramBinCount, sizeof(std::uint32_t), true, false, "HDR histogram");
  if (!histogram_buffer_result) {
    return std::unexpected(histogram_buffer_result.error());
  }

  constexpr UINT kClearValues[4] = {0, 0, 0, 0};
  context->ClearUnorderedAccessViewUint(histogram_buffer_result->uav.get(), kClearValues);

  HistogramConstants constants{
      .width = width,
      .height = height,
  };
  auto constant_buffer_result = create_constant_buffer(device, constants);
  if (!constant_buffer_result) {
    return std::unexpected(constant_buffer_result.error());
  }

  ID3D11ShaderResourceView* srvs[] = {source_srv};
  ID3D11UnorderedAccessView* uavs[] = {histogram_buffer_result->uav.get()};
  ID3D11Buffer* cbs[] = {constant_buffer_result->get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetShaderResources(0, 1, srvs);
  context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
  context->CSSetConstantBuffers(0, 1, cbs);
  context->Dispatch((width + kThreadGroupSizeX - 1) / kThreadGroupSizeX,
                    (height + kThreadGroupSizeY - 1) / kThreadGroupSizeY, 1);
  clear_compute_bindings(context);

  // 只返回 GPU buffer；读回由上层在另一条 staging readback 完成后显式触发。
  return std::move(histogram_buffer_result.value());
}

auto dispatch_tone_map(ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11ComputeShader* shader, ID3D11ShaderResourceView* source_srv,
                       std::uint32_t width, std::uint32_t height, float content_peak_nits)
    -> std::expected<StructuredBuffer, std::string> {
  const std::uint64_t pixel_count_u64 = static_cast<std::uint64_t>(width) * height;
  if (pixel_count_u64 == 0 || pixel_count_u64 > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected("HDR image dimensions are invalid");
  }
  const auto pixel_count = static_cast<std::uint32_t>(pixel_count_u64);

  auto base_buffer_result =
      create_structured_buffer(device, pixel_count, kBaseBytesPerPixel, true, true, "HDR base");
  if (!base_buffer_result) {
    return std::unexpected(base_buffer_result.error());
  }

  auto constant_buffer_result =
      create_constant_buffer(device, make_tone_map_constants(content_peak_nits));
  if (!constant_buffer_result) {
    return std::unexpected(constant_buffer_result.error());
  }

  ID3D11ShaderResourceView* srvs[] = {source_srv};
  ID3D11UnorderedAccessView* uavs[] = {base_buffer_result->uav.get()};
  ID3D11Buffer* cbs[] = {constant_buffer_result->get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetShaderResources(0, 1, srvs);
  context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
  context->CSSetConstantBuffers(0, 1, cbs);
  context->Dispatch((width + kThreadGroupSizeX - 1) / kThreadGroupSizeX,
                    (height + kThreadGroupSizeY - 1) / kThreadGroupSizeY, 1);
  clear_compute_bindings(context);

  return base_buffer_result;
}

auto dispatch_gain_compute(ID3D11Device* device, ID3D11DeviceContext* context,
                           ID3D11ComputeShader* shader, ID3D11ShaderResourceView* source_srv,
                           const StructuredBuffer& base, std::uint32_t width, std::uint32_t height)
    -> std::expected<GainComputeOutputs, std::string> {
  const std::uint64_t pixel_count_u64 = static_cast<std::uint64_t>(width) * height;
  if (pixel_count_u64 == 0 || pixel_count_u64 > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected("HDR image dimensions are invalid");
  }

  const std::uint32_t pixel_count = static_cast<std::uint32_t>(pixel_count_u64);
  const std::uint32_t groups_x = (width + kThreadGroupSizeX - 1) / kThreadGroupSizeX;
  const std::uint32_t groups_y = (height + kThreadGroupSizeY - 1) / kThreadGroupSizeY;
  const std::uint64_t tile_count_u64 = static_cast<std::uint64_t>(groups_x) * groups_y;
  if (tile_count_u64 == 0 || tile_count_u64 > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected("HDR tile dimensions are invalid");
  }
  const std::uint32_t tile_count = static_cast<std::uint32_t>(tile_count_u64);

  auto gain_buffer_result = create_structured_buffer(device, pixel_count, kGainLog2ElementBytes,
                                                     true, true, "HDR gain log2");
  if (!gain_buffer_result) {
    return std::unexpected(gain_buffer_result.error());
  }

  auto tile_minmax_result = create_structured_buffer(device, tile_count, kTileMinMaxElementBytes,
                                                     true, true, "HDR gain tile minmax");
  if (!tile_minmax_result) {
    return std::unexpected(tile_minmax_result.error());
  }

  GainComputeConstants constants{
      .width = width,
      .height = height,
      .groups_x = groups_x,
  };
  auto constant_buffer_result = create_constant_buffer(device, constants);
  if (!constant_buffer_result) {
    return std::unexpected(constant_buffer_result.error());
  }

  ID3D11ShaderResourceView* srvs[] = {source_srv, base.srv.get()};
  ID3D11UnorderedAccessView* uavs[] = {gain_buffer_result->uav.get(),
                                       tile_minmax_result->uav.get()};
  ID3D11Buffer* cbs[] = {constant_buffer_result->get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetShaderResources(0, 2, srvs);
  context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
  context->CSSetConstantBuffers(0, 1, cbs);
  context->Dispatch(groups_x, groups_y, 1);
  clear_compute_bindings(context);

  return GainComputeOutputs{
      .gain_log2_rgb_buffer = std::move(gain_buffer_result.value()),
      .tile_minmax_buffer = std::move(tile_minmax_result.value()),
  };
}

auto dispatch_reduce_tile_minmax(ID3D11Device* device, ID3D11DeviceContext* context,
                                 ID3D11ComputeShader* shader,
                                 const StructuredBuffer& tile_minmax_buffer)
    -> std::expected<FloatMinMax, std::string> {
  std::uint32_t current_count = tile_minmax_buffer.element_count;
  ID3D11ShaderResourceView* current_srv = tile_minmax_buffer.srv.get();
  StructuredBuffer intermediate_buffer;

  while (true) {
    const std::uint32_t group_count =
        (current_count + kReductionThreadCount - 1) / kReductionThreadCount;
    auto output_buffer_result = create_structured_buffer(
        device, group_count, kTileMinMaxElementBytes, true, true, "HDR gain tile reduce partial");
    if (!output_buffer_result) {
      return std::unexpected(output_buffer_result.error());
    }

    ReduceConstants constants{.element_count = current_count};
    auto constant_buffer_result = create_constant_buffer(device, constants);
    if (!constant_buffer_result) {
      return std::unexpected(constant_buffer_result.error());
    }

    ID3D11ShaderResourceView* srvs[] = {current_srv};
    ID3D11UnorderedAccessView* uavs[] = {output_buffer_result->uav.get()};
    ID3D11Buffer* cbs[] = {constant_buffer_result->get()};
    context->CSSetShader(shader, nullptr, 0);
    context->CSSetShaderResources(0, 1, srvs);
    context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    context->CSSetConstantBuffers(0, 1, cbs);
    context->Dispatch(group_count, 1, 1);
    clear_compute_bindings(context);

    if (group_count == 1) {
      auto minmax_values =
          read_buffer_values<FloatMinMax>(device, context, output_buffer_result->buffer.get(), 1);
      if (!minmax_values) {
        return std::unexpected(minmax_values.error());
      }
      return minmax_values->front();
    }

    intermediate_buffer = std::move(output_buffer_result.value());
    current_srv = intermediate_buffer.srv.get();
    current_count = group_count;
  }
}

auto finalize_gain_range(FloatMinMax reduced_range)
    -> std::expected<std::pair<float, float>, std::string> {
  float min_gain_log2 = reduced_range.min_value;
  float max_gain_log2 = reduced_range.max_value;
  if (!std::isfinite(min_gain_log2) || !std::isfinite(max_gain_log2)) {
    return std::unexpected("HDR gain range contains non-finite values");
  }

  min_gain_log2 = std::clamp(min_gain_log2, kGainMapMinClamp, kGainMapMaxClamp);
  max_gain_log2 = std::clamp(max_gain_log2, kGainMapMinClamp, kGainMapMaxClamp);
  if (std::fabs(max_gain_log2 - min_gain_log2) < std::numeric_limits<float>::epsilon()) {
    max_gain_log2 = std::min(max_gain_log2 + kGainMapMinRange, kGainMapMaxClamp);
  }
  if (max_gain_log2 <= min_gain_log2) {
    max_gain_log2 = min_gain_log2 + kGainMapMinRange;
  }

  return std::pair{min_gain_log2, max_gain_log2};
}

auto merge_gain_range_from_tiles(ID3D11Device* device, ID3D11DeviceContext* context,
                                 ID3D11ComputeShader* shader,
                                 const GainComputeOutputs& gain_outputs)
    -> std::expected<std::pair<float, float>, std::string> {
  auto reduced_range =
      dispatch_reduce_tile_minmax(device, context, shader, gain_outputs.tile_minmax_buffer);
  if (!reduced_range) {
    return std::unexpected(reduced_range.error());
  }
  return finalize_gain_range(reduced_range.value());
}

auto dispatch_gain_quantize(ID3D11Device* device, ID3D11DeviceContext* context,
                            ID3D11ComputeShader* shader, const GainComputeOutputs& gain_outputs,
                            std::uint32_t width, std::uint32_t height, float min_gain_log2,
                            float max_gain_log2) -> std::expected<StructuredBuffer, std::string> {
  const std::uint64_t pixel_count_u64 = static_cast<std::uint64_t>(width) * height;
  if (pixel_count_u64 == 0 || pixel_count_u64 > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected("HDR image dimensions are invalid");
  }
  const std::uint32_t pixel_count = static_cast<std::uint32_t>(pixel_count_u64);

  auto gainmap_result = create_structured_buffer(device, pixel_count, kGainMapBytesPerPixel, true,
                                                 false, "HDR gain map bgra8");
  if (!gainmap_result) {
    return std::unexpected(gainmap_result.error());
  }

  GainQuantizeConstants constants{
      .width = width,
      .height = height,
      .min_gain_log2 = min_gain_log2,
      .max_gain_log2 = max_gain_log2,
      .gamma = kGainMapGamma,
  };
  auto constant_buffer_result = create_constant_buffer(device, constants);
  if (!constant_buffer_result) {
    return std::unexpected(constant_buffer_result.error());
  }

  ID3D11ShaderResourceView* srvs[] = {gain_outputs.gain_log2_rgb_buffer.srv.get()};
  ID3D11UnorderedAccessView* uavs[] = {gainmap_result->uav.get()};
  ID3D11Buffer* cbs[] = {constant_buffer_result->get()};
  context->CSSetShader(shader, nullptr, 0);
  context->CSSetShaderResources(0, 1, srvs);
  context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
  context->CSSetConstantBuffers(0, 1, cbs);
  context->Dispatch((width + kThreadGroupSizeX - 1) / kThreadGroupSizeX,
                    (height + kThreadGroupSizeY - 1) / kThreadGroupSizeY, 1);
  clear_compute_bindings(context);

  return gainmap_result;
}

}  // namespace gpu_preprocess

auto begin_ultrahdr_preprocess(ID3D11Texture2D* texture, HdrShaderResources& shaders)
    -> std::expected<UltraHdrPreprocessSession, std::string> {
  if (!texture) {
    return std::unexpected("Texture cannot be null");
  }

  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
    return std::unexpected(
        std::format("Unexpected HDR texture format: {}", std::to_underlying(desc.Format)));
  }
  if (desc.Width == 0 || desc.Height == 0) {
    return std::unexpected("HDR texture has empty dimensions");
  }

  try {
    wil::com_ptr<ID3D11Device> device;
    texture->GetDevice(device.put());
    THROW_HR_IF_NULL(E_POINTER, device);

    wil::com_ptr<ID3D11DeviceContext> context;
    device->GetImmediateContext(context.put());
    THROW_HR_IF_NULL(E_POINTER, context);

    if (!shaders.histogram) {
      auto resources = gpu_preprocess::create_shader_resources(device.get());
      if (!resources) {
        return std::unexpected(resources.error());
      }
      shaders = std::move(resources.value());
    }

    auto source_srv_result = gpu_preprocess::create_source_srv(device.get(), texture);
    if (!source_srv_result) {
      return std::unexpected(source_srv_result.error());
    }

    auto histogram_result =
        gpu_preprocess::dispatch_histogram(device.get(), context.get(), shaders.histogram.get(),
                                           source_srv_result->get(), desc.Width, desc.Height);
    if (!histogram_result) {
      return std::unexpected(histogram_result.error());
    }

    return UltraHdrPreprocessSession{
        .device = std::move(device),
        .context = std::move(context),
        .source_srv = std::move(source_srv_result.value()),
        .histogram_buffer = std::move(histogram_result->buffer),
        .width = desc.Width,
        .height = desc.Height,
    };
  } catch (const wil::ResultException& e) {
    return std::unexpected(std::format("HDR GPU preprocess setup failed: {}", e.what()));
  } catch (const std::exception& e) {
    return std::unexpected(std::format("HDR GPU preprocess setup failed: {}", e.what()));
  } catch (...) {
    return std::unexpected("HDR GPU preprocess setup failed");
  }
}

auto finish_ultrahdr_preprocess(UltraHdrPreprocessSession& session,
                                const HdrShaderResources& shaders)
    -> std::expected<UltraHdrPreparedImages, std::string> {
  if (!session.device || !session.context || !session.source_srv || !session.histogram_buffer ||
      session.width == 0 || session.height == 0) {
    return std::unexpected("Invalid Ultra HDR preprocess session");
  }

  try {
    const auto total_start = std::chrono::steady_clock::now();

    // 直方图 dispatch 已在 begin 阶段提交；此处的 Map 会等待它完成，
    // 但调用方可以在此之前先完成 JXR staging texture 的 Map 和 CPU 任务启动。
    const auto histogram_start = std::chrono::steady_clock::now();
    auto histogram_result = gpu_preprocess::read_buffer_values<std::uint32_t>(
        session.device.get(), session.context.get(), session.histogram_buffer.get(),
        gpu_preprocess::kHistogramBinCount);
    if (!histogram_result) {
      return std::unexpected(histogram_result.error());
    }

    const float content_peak_nits = gpu_preprocess::compute_content_peak_nits(*histogram_result);
    const auto histogram_ms = gpu_preprocess::elapsed_ms(histogram_start);

    const auto tone_map_start = std::chrono::steady_clock::now();
    auto base_result = gpu_preprocess::dispatch_tone_map(
        session.device.get(), session.context.get(), shaders.tone_map.get(),
        session.source_srv.get(), session.width, session.height, content_peak_nits);
    if (!base_result) {
      return std::unexpected(base_result.error());
    }
    const auto tone_map_ms = gpu_preprocess::elapsed_ms(tone_map_start);

    const auto gain_compute_start = std::chrono::steady_clock::now();
    auto gain_compute_result = gpu_preprocess::dispatch_gain_compute(
        session.device.get(), session.context.get(), shaders.gain_compute.get(),
        session.source_srv.get(), *base_result, session.width, session.height);
    if (!gain_compute_result) {
      return std::unexpected(gain_compute_result.error());
    }
    const auto gain_compute_ms = gpu_preprocess::elapsed_ms(gain_compute_start);

    const auto gain_range_start = std::chrono::steady_clock::now();
    auto gain_range_result = gpu_preprocess::merge_gain_range_from_tiles(
        session.device.get(), session.context.get(), shaders.gain_reduce.get(),
        gain_compute_result.value());
    if (!gain_range_result) {
      return std::unexpected(gain_range_result.error());
    }
    const auto gain_range_ms = gpu_preprocess::elapsed_ms(gain_range_start);

    const auto gain_quantize_start = std::chrono::steady_clock::now();
    auto gainmap_buffer_result = gpu_preprocess::dispatch_gain_quantize(
        session.device.get(), session.context.get(), shaders.gain_quantize.get(),
        gain_compute_result.value(), session.width, session.height, gain_range_result->first,
        gain_range_result->second);
    if (!gainmap_buffer_result) {
      return std::unexpected(gainmap_buffer_result.error());
    }
    const auto gain_quantize_ms = gpu_preprocess::elapsed_ms(gain_quantize_start);

    // 先提交所有 GPU 计算，避免底图读回阻塞后续 dispatch。
    const auto base_readback_start = std::chrono::steady_clock::now();
    auto base_bgra8_result = gpu_preprocess::read_buffer_bytes(
        session.device.get(), session.context.get(), base_result->buffer.get(),
        static_cast<std::size_t>(base_result->element_count) * gpu_preprocess::kBaseBytesPerPixel);
    if (!base_bgra8_result) {
      return std::unexpected(base_bgra8_result.error());
    }
    const auto base_readback_ms = gpu_preprocess::elapsed_ms(base_readback_start);

    const auto gain_readback_start = std::chrono::steady_clock::now();
    auto gainmap_bgra8_result = gpu_preprocess::read_buffer_bytes(
        session.device.get(), session.context.get(), gainmap_buffer_result->buffer.get(),
        static_cast<std::size_t>(gainmap_buffer_result->element_count) *
            gpu_preprocess::kGainMapBytesPerPixel);
    if (!gainmap_bgra8_result) {
      return std::unexpected(gainmap_bgra8_result.error());
    }
    const auto gain_readback_ms = gpu_preprocess::elapsed_ms(gain_readback_start);

    Logger().debug(
        "HDR preprocess: histogram={} ms, tone_map={} ms, gain_compute={} ms, "
        "gain_range={} ms, gain_quantize={} ms, base_readback={} ms, gain_readback={} ms, "
        "total={} ms, content_peak_nits={:.4f}, gain_range=[{:.4f}, {:.4f}]",
        histogram_ms, tone_map_ms, gain_compute_ms, gain_range_ms, gain_quantize_ms,
        base_readback_ms, gain_readback_ms, gpu_preprocess::elapsed_ms(total_start),
        content_peak_nits, gain_range_result->first, gain_range_result->second);

    return UltraHdrPreparedImages{
        .base_bgra8 = std::move(base_bgra8_result.value()),
        .gainmap_bgra8 = std::move(gainmap_bgra8_result.value()),
        .min_gain_log2 = gain_range_result->first,
        .max_gain_log2 = gain_range_result->second,
        .width = session.width,
        .height = session.height,
    };
  } catch (const wil::ResultException& e) {
    return std::unexpected(std::format("HDR GPU preprocess failed: {}", e.what()));
  } catch (const std::exception& e) {
    return std::unexpected(std::format("HDR GPU preprocess failed: {}", e.what()));
  } catch (...) {
    return std::unexpected("HDR GPU preprocess failed");
  }
}

}  // namespace features::screenshot::hdr_encoder
