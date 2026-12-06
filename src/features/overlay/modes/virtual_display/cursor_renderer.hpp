#pragma once

#include "vendor/std.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::modes::virtual_display::cursor_renderer {

// 初始化自绘光标 D3D11 资源（顶点/常缓冲、点采样器、三类着色器与 HDR SDR 白电平倍率）
auto initialize(core::AppState& state) -> std::expected<void, std::string>;

// 释放自绘光标纹理缓存与 D3D11 资源
auto cleanup(core::AppState& state) -> void;

// 在当前已绑定的后缓冲 RTV 上叠加绘制虚拟屏光标（需在持有 host.render_mutex 时调用）
auto draw_cursor(core::AppState& state) -> void;

}  // namespace features::overlay::modes::virtual_display::cursor_renderer
