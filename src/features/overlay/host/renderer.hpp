#pragma once

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"

namespace features::overlay::host::renderer {

// 初始化 D3D11 上下文、基础着色器与自绘光标渲染器
auto initialize_rendering(core::AppState& state) -> std::expected<void, std::string>;

// 调整交换链大小并释放旧 scene_texture 缓存
auto resize_rendering(core::AppState& state) -> std::expected<void, std::string>;

// 渲染 WGC 捕获帧：MoveWindow 直出后缓冲；VirtualDisplay 经 scene_texture 缓存后再叠加光标
auto render_frame(core::AppState& state, wil::com_ptr<ID3D11Texture2D> frame_texture) -> void;

// VirtualDisplay 模式下复用已缓存的场景纹理重绘叠加层（120Hz 光标移动刷新或离屏擦除）。
// blocking=false 时若正在渲染新帧则跳过；blocking=true 用于状态切换时立即擦除光标。
auto redraw_current_frame(core::AppState& state, bool blocking = false) -> void;

// 释放所有 D3D11 资源与光标纹理缓存
auto cleanup_rendering(core::AppState& state) -> void;

}  // namespace features::overlay::host::renderer
