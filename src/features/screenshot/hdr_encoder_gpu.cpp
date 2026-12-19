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

constexpr float kScRgbReferenceWhiteNits = 80.0f;
constexpr float kMaxPqLinear = kMaxHdrNits / kScRgbReferenceWhiteNits;
constexpr std::uint32_t kHistogramBinCount = 4096;
constexpr double kContentPeakPercentile = 0.9994;

// 沿用旧版的 PQ 曲线曝光。120 nit 是映射目标（scRGB 1.5），不是 SDR 文件的白色上限。
constexpr float kToneMapTargetPeakNits = 120.0f;
constexpr float kShoulderStartLinear = 0.8f;

constexpr float kGainMapGamma = 1.0f;
constexpr float kGainMapMinClamp = -14.3f;
constexpr float kGainMapMaxClamp = 15.6f;
constexpr float kGainMapMinRange = 0.1f;

struct HistogramConstants {
  std::uint32_t width;
  std::uint32_t height;
  float max_pq_linear = kMaxPqLinear;
  std::uint32_t bin_count = kHistogramBinCount;
};

struct ToneMapConstants {
  float content_peak_pq;
  float target_peak_pq;
  float shoulder_start_pq;
  float max_pq_linear = kMaxPqLinear;
  float target_peak_linear = kToneMapTargetPeakNits / kScRgbReferenceWhiteNits;
  float shoulder_start_linear = kShoulderStartLinear;
  float _padding[2] = {};
};

struct GainComputeConstants {
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t groups_x;
  float reference_white_nits = kUltraHdrReferenceWhiteNits;
  float sc_rgb_white_nits = kScRgbReferenceWhiteNits;
  float max_hdr_nits = kMaxHdrNits;
  float offset_nits = kGainMapOffset * kUltraHdrReferenceWhiteNits;
  float _padding = 0.0f;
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

// 三个 pass 直接读取同一张 FP16 纹理，在各自的计算域内处理线性 scRGB。
const std::string kHdrSource = R"(
Texture2D<float4> gSource : register(t0);

float3 load_scrgb(uint2 pixel) {
    float3 rgb = gSource.Load(int3(pixel, 0)).rgb;
    return float3(isfinite(rgb.r) ? max(rgb.r, 0.0f) : 0.0f,
                  isfinite(rgb.g) ? max(rgb.g, 0.0f) : 0.0f,
                  isfinite(rgb.b) ? max(rgb.b, 0.0f) : 0.0f);
}
)";

const std::string kHistogramComputeShader = kHdrSource + R"(
RWStructuredBuffer<uint> gHistogram : register(u0);

cbuffer HistogramConstants : register(b0) {
    uint gWidth;
    uint gHeight;
    float gMaxPqLinear;
    uint gBinCount;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= gWidth || id.y >= gHeight) return;

    float y = dot(load_scrgb(id.xy), float3(0.2126390040f, 0.7151686549f, 0.0721923187f));
    uint bin = (uint)(saturate(y / gMaxPqLinear) * gBinCount);
    InterlockedAdd(gHistogram[min(bin, gBinCount - 1u)], 1u);
}
)";

const std::string kToneMapComputeShader = kHdrSource + R"(
RWStructuredBuffer<uint> gBasePixels : register(u0);

cbuffer ToneMapConstants : register(b0) {
    float gContentPeakPq;
    float gTargetPeakPq;
    float gShoulderStartPq;
    float gMaxPqLinear;
    float gTargetPeakLinear;
    float gShoulderStartLinear;
    float2 gPadding;
};

static const float kPqC1 = 107.0f / 128.0f;
static const float kPqC2 = 2413.0f / 128.0f;
static const float kPqC3 = 2392.0f / 128.0f;
static const float kPqM = 2523.0f / 32.0f;
static const float kPqN = 1305.0f / 8192.0f;

float linear_to_pq(float value) {
    if (value <= 0.0f) return 0.0f;
    float v = pow(saturate(value / gMaxPqLinear), kPqN);
    return pow((kPqC1 + kPqC2 * v) / (1.0f + kPqC3 * v), kPqM);
}

float pq_to_linear(float value) {
    float v = pow(abs(value), 1.0f / kPqM);
    float denominator = kPqC2 - kPqC3 * v;
    if (denominator <= 0.0f) return 0.0f;
    float normalized = max(v - kPqC1, 0.0f) / denominator;
    return sign(value) * pow(normalized, 1.0f / kPqN) * gMaxPqLinear;
}

// 沿用旧版的 Rec.709 → XYZ → LMS → ICtCp 变换，在感知空间一起处理亮度和色度。
float3 rec709_to_ictcp(float3 rgb) {
    float3 xyz = mul(float3x3(
        0.4123907983f, 0.3575843275f, 0.1804807931f,
        0.2126390040f, 0.7151686549f, 0.0721923187f,
        0.0193308182f, 0.1191947833f, 0.9505321383f), rgb);
    float3 lms = mul(float3x3(
         0.3592f, 0.6976f, -0.0358f,
        -0.1922f, 1.1004f,  0.0755f,
         0.0070f, 0.0749f,  0.8434f), xyz);
    float3 pq = float3(linear_to_pq(lms.x), linear_to_pq(lms.y), linear_to_pq(lms.z));
    return mul(float3x3(
        0.5000f,  0.5000f,  0.0000f,
        1.6137f, -3.3234f,  1.7097f,
        4.3780f, -4.2455f, -0.1325f), pq);
}

float3 ictcp_to_rec709(float3 ictcp) {
    float3 pq = mul(float3x3(
        1.0f,  0.0086051457f,  0.1110356045f,
        1.0f, -0.0086051457f, -0.1110356045f,
        1.0f,  0.5600488596f, -0.3206374702f), ictcp);
    float3 lms = float3(pq_to_linear(pq.x), pq_to_linear(pq.y), pq_to_linear(pq.z));
    float3 xyz = mul(float3x3(
         2.0701800567f, -1.3264568761f,  0.2066160068f,
         0.3649882500f,  0.6804673629f, -0.0454217531f,
        -0.0495955422f, -0.0494211612f,  1.1879959417f), lms);
    return mul(float3x3(
         3.2409698963f, -1.5373831987f, -0.4986107647f,
        -0.9692436457f,  1.8759675026f,  0.0415550582f,
         0.0556300804f, -0.2039769590f,  1.0569715500f), xyz);
}

float apply_highlight_shoulder(float mapped_pq) {
    if (mapped_pq <= gShoulderStartPq) return mapped_pq;

    // 在线性亮度上连接 (0.8, 0.8)、(1, 1)、(1.5, 1) 三个二次贝塞尔控制点。
    // 起点与原曲线相切，终点水平到达白色；只压缩 I，不对 RGB 分通道弯曲。
    float dx = pq_to_linear(mapped_pq) - gShoulderStartLinear;
    float span = 1.0f - gShoulderStartLinear;
    float curvature = gTargetPeakLinear - 2.0f + gShoulderStartLinear;
    float t = saturate(dx / (span + sqrt(span * span + curvature * dx)));
    return linear_to_pq(1.0f - span * (1.0f - t) * (1.0f - t));
}

float3 tone_map(float3 rgb) {
    if (gContentPeakPq <= gTargetPeakPq) return rgb;

    float3 ictcp = rec709_to_ictcp(rgb);
    float intensity = ictcp.x;
    if (intensity <= 0.0f) return 0.0f;

    float a = gTargetPeakPq / (gContentPeakPq * gContentPeakPq);
    float mapped = intensity * (1.0f + a * intensity) / (1.0f + intensity / gTargetPeakPq);
    mapped = apply_highlight_shoulder(mapped);

    // 色度按亮度压缩比的平方根衰减，让彩色高光保留更多原色。
    ictcp.x = mapped;
    ictcp.yz *= sqrt(mapped / intensity);
    return ictcp_to_rec709(ictcp);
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

    float3 rgb = tone_map(load_scrgb(id.xy));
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
    float gScRgbWhiteNits;
    float gMaxHdrNits;
    float gOffsetNits;
    float gPadding;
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
    float gain = log2((hdr_nits + gOffsetNits) / (sdr_nits + gOffsetNits));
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
        float3 hdrNits = min(load_scrgb(dispatchThreadId.xy) * gScRgbWhiteNits, gMaxHdrNits);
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

auto compute_content_peak_nits(const std::vector<std::uint32_t>& histogram,
                               std::uint64_t pixel_count) -> float {
  // 按整幅画面的面积取亮度 P99.94，避免极少量光源主导夜景曝光。
  const auto rank = static_cast<std::uint64_t>(
      std::ceil(static_cast<double>(pixel_count) * (1.0 - kContentPeakPercentile)));
  std::uint64_t cumulative = 0;
  for (std::size_t i = histogram.size(); i > 0; --i) {
    cumulative += histogram[i - 1];
    if (cumulative >= rank) {
      const float peak = (static_cast<float>(i) - 0.5f) * (kMaxHdrNits / kHistogramBinCount);
      return std::max(peak, kToneMapTargetPeakNits);
    }
  }
  return kToneMapTargetPeakNits;
}

// 帧级阈值只转换一次，与着色器的 ST 2084 变换使用相同的 10000 nit 标尺。
auto nits_to_pq(float nits) -> float {
  constexpr float kC1 = 107.0f / 128.0f;
  constexpr float kC2 = 2413.0f / 128.0f;
  constexpr float kC3 = 2392.0f / 128.0f;
  constexpr float kM = 2523.0f / 32.0f;
  constexpr float kN = 1305.0f / 8192.0f;
  const float v = std::pow(nits / kMaxHdrNits, kN);
  return std::pow((kC1 + kC2 * v) / (1.0f + kC3 * v), kM);
}

auto make_tone_map_constants(float peak_nits) -> ToneMapConstants {
  return {
      .content_peak_pq = nits_to_pq(peak_nits),
      .target_peak_pq = nits_to_pq(kToneMapTargetPeakNits),
      .shoulder_start_pq = nits_to_pq(kShoulderStartLinear * kScRgbReferenceWhiteNits),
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
      {kToneMapComputeShader, "HDR ICtCp tone map", shaders.tone_map},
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

    const auto pixel_count = static_cast<std::uint64_t>(session.width) * session.height;
    const float content_peak_nits =
        gpu_preprocess::compute_content_peak_nits(*histogram_result, pixel_count);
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
