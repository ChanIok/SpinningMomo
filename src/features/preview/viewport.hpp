#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "utils/graphics/d3d.hpp"

namespace features::preview::viewport {

// UI 线程移动游戏窗口时所需的屏幕与游戏窗口快照
struct MoveContext {
  RECT screen_rect{};
  RECT game_window_rect{};
};

// 更新视口矩形状态（线程安全）
auto update_viewport_rect(core::AppState& state) -> void;

// 判断客户区坐标是否命中当前视口框（线程安全）
auto is_point_in_viewport(core::AppState& state, POINT pt) -> bool;

// 判断游戏窗口当前是否完全处于工作屏内（线程安全）
auto is_game_window_fully_visible(core::AppState& state) -> bool;

// 获取用于移动游戏窗口的几何快照（线程安全）
auto get_move_context(core::AppState& state) -> std::optional<MoveContext>;

// 更新视口状态并复用动态顶点缓冲绘制视口框（调用方需持有 render_mutex）
auto render_viewport_frame(core::AppState& state, ID3D11DeviceContext* context,
                           ID3D11Buffer* vertex_buffer,
                           const utils::graphics::d3d::ShaderResources& shaders) -> void;

}  // namespace features::preview::viewport
