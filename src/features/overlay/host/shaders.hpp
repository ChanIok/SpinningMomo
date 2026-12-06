#pragma once

#include "vendor/std.hpp"

namespace features::overlay::host::shaders {

// 基本画面渲染着色器（将 WGC 捕获纹理缩放到叠加层窗口）
inline const std::string BASIC_VERTEX_SHADER = R"(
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

inline const std::string BASIC_PIXEL_SHADER = R"(
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 texCoord : TEXCOORD) : SV_Target {
    return tex.Sample(samp, texCoord);
}
)";

}  // namespace features::overlay::host::shaders
