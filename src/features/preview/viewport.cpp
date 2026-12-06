#include "features/preview/viewport.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "features/preview/state.hpp"
#include "features/preview/types.hpp"
#include "utils/logger/logger.hpp"

namespace features::preview::viewport {

namespace {

auto get_game_window_screen_rect(HWND target_window) -> RECT {
  RECT rect{};
  if (target_window && IsWindow(target_window)) {
    GetWindowRect(target_window, &rect);
  }
  return rect;
}

auto update_viewport_state_locked(PreviewState& preview) -> void {
  if (!preview.target_window || !preview.hwnd) {
    return;
  }

  const RECT game_rect = get_game_window_screen_rect(preview.target_window);
  preview.game_window_rect = game_rect;

  if (!preview.has_screen_rect) {
    preview.viewport = {};
    preview.viewport.visible = false;
    return;
  }

  const RECT& screen_rect = preview.screen_rect;

  RECT visible_area{};
  if (!IntersectRect(&visible_area, &game_rect, &screen_rect)) {
    visible_area = {};
  }
  preview.viewport.visible_game_area = visible_area;

  const bool fully_visible =
      (game_rect.left >= screen_rect.left && game_rect.top >= screen_rect.top &&
       game_rect.right <= screen_rect.right && game_rect.bottom <= screen_rect.bottom);
  preview.viewport.game_window_fully_visible = fully_visible;

  if (fully_visible) {
    preview.viewport.visible = false;
    preview.viewport.viewport_rect = {};
    return;
  }

  preview.viewport.visible = true;

  RECT client_rect{};
  GetClientRect(preview.hwnd, &client_rect);
  const float preview_width = static_cast<float>(client_rect.right - client_rect.left);
  const float preview_height = static_cast<float>(client_rect.bottom - client_rect.top);
  const float game_width = static_cast<float>(game_rect.right - game_rect.left);
  const float game_height = static_cast<float>(game_rect.bottom - game_rect.top);

  if (preview_width <= 0.0f || preview_height <= 0.0f || game_width <= 0.0f ||
      game_height <= 0.0f) {
    preview.viewport.viewport_rect = {};
    return;
  }

  const float relative_left =
      std::clamp(static_cast<float>(visible_area.left - game_rect.left) / game_width, 0.0f, 1.0f);
  const float relative_top =
      std::clamp(static_cast<float>(visible_area.top - game_rect.top) / game_height, 0.0f, 1.0f);
  const float relative_right =
      std::clamp(static_cast<float>(visible_area.right - game_rect.left) / game_width, 0.0f, 1.0f);
  const float relative_bottom =
      std::clamp(static_cast<float>(visible_area.bottom - game_rect.top) / game_height, 0.0f, 1.0f);

  preview.viewport.viewport_rect = {
      static_cast<LONG>(relative_left * preview_width),
      static_cast<LONG>(relative_top * preview_height),
      static_cast<LONG>(relative_right * preview_width),
      static_cast<LONG>(relative_bottom * preview_height),
  };
}

auto build_viewport_vertices_locked(const PreviewState& preview,
                                    std::array<ViewportVertex, VIEWPORT_VERTEX_COUNT>& vertices)
    -> bool {
  if (!preview.viewport.visible || !preview.hwnd) {
    return false;
  }

  RECT client_rect{};
  GetClientRect(preview.hwnd, &client_rect);
  const float preview_width = static_cast<float>(client_rect.right - client_rect.left);
  const float preview_height = static_cast<float>(client_rect.bottom - client_rect.top);
  if (preview_width <= 0.0f || preview_height <= 0.0f) {
    return false;
  }

  const RECT& visible_area = preview.viewport.visible_game_area;
  const RECT& game_rect = preview.game_window_rect;
  const float game_width = static_cast<float>(game_rect.right - game_rect.left);
  const float game_height = static_cast<float>(game_rect.bottom - game_rect.top);
  if (game_width <= 0.0f || game_height <= 0.0f) {
    return false;
  }

  const float viewport_left =
      std::clamp(static_cast<float>(visible_area.left - game_rect.left) / game_width, 0.0f, 1.0f);
  const float viewport_top =
      std::clamp(static_cast<float>(visible_area.top - game_rect.top) / game_height, 0.0f, 1.0f);
  const float viewport_right =
      std::clamp(static_cast<float>(visible_area.right - game_rect.left) / game_width, 0.0f, 1.0f);
  const float viewport_bottom =
      std::clamp(static_cast<float>(visible_area.bottom - game_rect.top) / game_height, 0.0f, 1.0f);

  const float line_width_px = static_cast<float>(preview.dpi_sizes.viewport_line_width);
  const float half_thickness_x = (line_width_px / 2.0f) / preview_width;
  const float half_thickness_y = (line_width_px / 2.0f) / preview_height;

  // 视口框颜色 RGBA(255, 160, 80, 0.8)
  constexpr ViewportVertex::Color frame_color = {255.0f / 255.0f, 160.0f / 255.0f, 80.0f / 255.0f,
                                                 0.8f};

  size_t index = 0;
  auto add_rect = [&](float x1, float y1, float x2, float y2, float x3, float y3, float x4,
                      float y4) {
    vertices[index++] = {{x1, y1}, frame_color};
    vertices[index++] = {{x2, y2}, frame_color};
    vertices[index++] = {{x3, y3}, frame_color};
    vertices[index++] = {{x3, y3}, frame_color};
    vertices[index++] = {{x4, y4}, frame_color};
    vertices[index++] = {{x1, y1}, frame_color};
  };

  // 上边（水平矩形）
  add_rect(viewport_left - half_thickness_x, viewport_top - half_thickness_y,
           viewport_right + half_thickness_x, viewport_top - half_thickness_y,
           viewport_right + half_thickness_x, viewport_top + half_thickness_y,
           viewport_left - half_thickness_x, viewport_top + half_thickness_y);

  // 下边（水平矩形）
  add_rect(viewport_left - half_thickness_x, viewport_bottom - half_thickness_y,
           viewport_right + half_thickness_x, viewport_bottom - half_thickness_y,
           viewport_right + half_thickness_x, viewport_bottom + half_thickness_y,
           viewport_left - half_thickness_x, viewport_bottom + half_thickness_y);

  // 左边（垂直矩形，避免与上下边重叠）
  add_rect(viewport_left - half_thickness_x, viewport_top + half_thickness_y,
           viewport_left + half_thickness_x, viewport_top + half_thickness_y,
           viewport_left + half_thickness_x, viewport_bottom - half_thickness_y,
           viewport_left - half_thickness_x, viewport_bottom - half_thickness_y);

  // 右边（垂直矩形，避免与上下边重叠）
  add_rect(viewport_right - half_thickness_x, viewport_top + half_thickness_y,
           viewport_right + half_thickness_x, viewport_top + half_thickness_y,
           viewport_right + half_thickness_x, viewport_bottom - half_thickness_y,
           viewport_right - half_thickness_x, viewport_bottom - half_thickness_y);

  return true;
}

}  // namespace

auto update_viewport_rect(core::AppState& state) -> void {
  auto& preview = *state.preview;
  std::scoped_lock lock(preview.viewport_mutex);
  update_viewport_state_locked(preview);
}

auto is_point_in_viewport(core::AppState& state, POINT pt) -> bool {
  auto& preview = *state.preview;
  std::scoped_lock lock(preview.viewport_mutex);
  const RECT& rect = preview.viewport.viewport_rect;
  return pt.x >= rect.left && pt.x <= rect.right && pt.y >= rect.top && pt.y <= rect.bottom;
}

auto is_game_window_fully_visible(core::AppState& state) -> bool {
  auto& preview = *state.preview;
  std::scoped_lock lock(preview.viewport_mutex);
  return preview.viewport.game_window_fully_visible;
}

auto get_move_context(core::AppState& state) -> std::optional<MoveContext> {
  auto& preview = *state.preview;
  std::scoped_lock lock(preview.viewport_mutex);
  if (!preview.has_screen_rect) {
    return std::nullopt;
  }
  return MoveContext{
      .screen_rect = preview.screen_rect,
      .game_window_rect = preview.game_window_rect,
  };
}

auto render_viewport_frame(core::AppState& state, ID3D11DeviceContext* context,
                           ID3D11Buffer* vertex_buffer,
                           const utils::graphics::d3d::ShaderResources& shaders) -> void {
  if (!context || !vertex_buffer) {
    return;
  }

  std::array<ViewportVertex, VIEWPORT_VERTEX_COUNT> vertices{};
  {
    auto& preview = *state.preview;
    std::scoped_lock lock(preview.viewport_mutex);
    update_viewport_state_locked(preview);
    if (!build_viewport_vertices_locked(preview, vertices)) {
      return;
    }
  }

  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT hr = context->Map(vertex_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (FAILED(hr)) {
    Logger().warn("Failed to map preview viewport vertex buffer, HRESULT: 0x{:08X}",
                  static_cast<unsigned int>(hr));
    return;
  }
  std::memcpy(mapped.pData, vertices.data(), sizeof(vertices));
  context->Unmap(vertex_buffer, 0);

  context->IASetInputLayout(shaders.input_layout.get());
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  const UINT stride = sizeof(ViewportVertex);
  const UINT offset = 0;
  context->IASetVertexBuffers(0, 1, &vertex_buffer, &stride, &offset);

  context->VSSetShader(shaders.vertex_shader.get(), nullptr, 0);
  context->PSSetShader(shaders.pixel_shader.get(), nullptr, 0);

  context->Draw(static_cast<UINT>(vertices.size()), 0);
}

}  // namespace features::preview::viewport
