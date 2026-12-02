#pragma once

#include "vendor/std.hpp"

namespace features::overlay::shaders {

// 基本渲染着色器（用于显示捕获的游戏画面）
const std::string BASIC_VERTEX_SHADER = R"(
struct VS_INPUT {
    float2 pos : POSITION;
    float2 tex : TEXCOORD;
};
struct PS_INPUT {
    float4 pos : SV_POSITION;
    float2 tex : TEXCOORD;
};
PS_INPUT main(VS_INPUT input) {
    PS_INPUT output;
    output.pos = float4(input.pos, 0.0f, 1.0f);
    output.tex = input.tex;
    return output;
}
)";

const std::string BASIC_PIXEL_SHADER = R"(
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 texCoord : TEXCOORD) : SV_Target {
    return tex.Sample(samp, texCoord);
}
)";

// 彩色自绘光标着色器：SDR 乘 1.0，HDR 硬件 sRGB->线性采样后乘 Windows SDR 白电平倍率。
const std::string CURSOR_COLOR_PIXEL_SHADER = R"(
cbuffer CursorConstants : register(b0) {
    float sdrWhiteScale;
    float isHdr;
    float2 _pad;
};
Texture2D<float4> cursorTex : register(t0);
SamplerState pointSamp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 texCoord : TEXCOORD) : SV_Target {
    float4 c = cursorTex.Sample(pointSamp, texCoord);
    return float4(c.rgb * sdrWhiteScale, c.a);
}
)";

// 彩色掩码光标着色器：直接从 scene_texture 读取干净底图，支持替换与按位异或。
const std::string CURSOR_MASKED_PIXEL_SHADER = R"(
cbuffer CursorConstants : register(b0) {
    float sdrWhiteScale;
    float isHdr;
    float2 _pad;
};
Texture2D<float4> bgTex : register(t0);
Texture2D<float4> cursorTex : register(t1);
SamplerState pointSamp : register(s0);

float3 linearToSrgb(float3 v) {
    v = saturate(v);
    return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * pow(v, 1.0f / 2.4f) - 0.055f);
}
float3 srgbToLinear(float3 v) {
    v = saturate(v);
    return (v <= 0.04045f) ? (v / 12.92f) : pow((v + 0.055f) / 1.055f, 2.4f);
}

float4 main(float4 pos : SV_POSITION, float2 texCoord : TEXCOORD) : SV_Target {
    float4 bg = bgTex.Load(int3(int2(pos.xy), 0));
    float4 cur = cursorTex.Sample(pointSamp, texCoord);
    if (cur.a < 0.5f) {
        float3 rgb = (isHdr > 0.5f) ? (srgbToLinear(cur.rgb) * sdrWhiteScale) : cur.rgb;
        return float4(rgb, 1.0f);
    }
    float3 bgSrgb = (isHdr > 0.5f) ? linearToSrgb(bg.rgb / max(sdrWhiteScale, 1e-4f)) : saturate(bg.rgb);
    uint3 bgU8 = (uint3)round(bgSrgb * 255.0f);
    uint3 curU8 = (uint3)round(saturate(cur.rgb) * 255.0f);
    float3 xoredSrgb = (float3)(bgU8 ^ curU8) / 255.0f;
    float3 outRgb = (isHdr > 0.5f) ? (srgbToLinear(xoredSrgb) * sdrWhiteScale) : xoredSrgb;
    return float4(outRgb, 1.0f);
}
)";

// 单色反色光标着色器（如 I-beam）：R=AND 掩码，G=XOR 掩码。
const std::string CURSOR_MONOCHROME_PIXEL_SHADER = R"(
cbuffer CursorConstants : register(b0) {
    float sdrWhiteScale;
    float isHdr;
    float2 _pad;
};
Texture2D<float4> bgTex : register(t0);
Texture2D<float2> cursorTex : register(t1);
SamplerState pointSamp : register(s0);

float3 linearToSrgb(float3 v) {
    v = saturate(v);
    return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * pow(v, 1.0f / 2.4f) - 0.055f);
}
float3 srgbToLinear(float3 v) {
    v = saturate(v);
    return (v <= 0.04045f) ? (v / 12.92f) : pow((v + 0.055f) / 1.055f, 2.4f);
}

float4 main(float4 pos : SV_POSITION, float2 texCoord : TEXCOORD) : SV_Target {
    float4 bg = bgTex.Load(int3(int2(pos.xy), 0));
    float2 mask = cursorTex.Sample(pointSamp, texCoord);
    bool andBit = mask.r > 0.5f;
    bool xorBit = mask.g > 0.5f;
    if (!andBit) {
        float3 c = xorBit ? float3(1.0f, 1.0f, 1.0f) : float3(0.0f, 0.0f, 0.0f);
        return float4(c * sdrWhiteScale, 1.0f);
    }
    if (!xorBit) {
        return bg;
    }
    float3 bgSrgb = (isHdr > 0.5f) ? linearToSrgb(bg.rgb / max(sdrWhiteScale, 1e-4f)) : saturate(bg.rgb);
    float3 invSrgb = 1.0f - bgSrgb;
    float3 outRgb = (isHdr > 0.5f) ? (srgbToLinear(invSrgb) * sdrWhiteScale) : invSrgb;
    return float4(outRgb, 1.0f);
}
)";

}  // namespace features::overlay::shaders
