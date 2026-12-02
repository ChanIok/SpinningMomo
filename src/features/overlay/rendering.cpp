#include "features/overlay/rendering.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/cursor.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/shaders.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "features/settings/state.hpp"
#include "utils/graphics/d3d.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::rendering {

namespace {

auto release_scene_texture_locked(RenderingState& rendering_state) -> void {
  rendering_state.scene_rtv.reset();
  rendering_state.scene_srv.reset();
  rendering_state.scene_texture.reset();
  rendering_state.scene_size = {};
  rendering_state.has_scene_frame = false;
}

auto ensure_scene_texture_locked(OverlayState& overlay_state) -> bool {
  auto& rendering_state = overlay_state.rendering;
  const int width = overlay_state.window.window_width;
  const int height = overlay_state.window.window_height;
  if (width <= 0 || height <= 0) {
    return false;
  }

  if (rendering_state.scene_texture && rendering_state.scene_rtv && rendering_state.scene_srv &&
      rendering_state.scene_size.cx == width && rendering_state.scene_size.cy == height) {
    return true;
  }

  release_scene_texture_locked(rendering_state);

  ID3D11Device* device = rendering_state.d3d_context.device.get();
  if (!device) {
    return false;
  }

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = rendering_state.d3d_context.swap_chain_format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

  HRESULT hr = device->CreateTexture2D(&desc, nullptr, rendering_state.scene_texture.put());
  if (FAILED(hr)) {
    Logger().error("Failed to create overlay scene texture ({}x{}), HRESULT: 0x{:08X}", width,
                   height, static_cast<unsigned int>(hr));
    return false;
  }

  hr = device->CreateRenderTargetView(rendering_state.scene_texture.get(), nullptr,
                                      rendering_state.scene_rtv.put());
  if (FAILED(hr)) {
    Logger().error("Failed to create overlay scene RTV, HRESULT: 0x{:08X}",
                   static_cast<unsigned int>(hr));
    release_scene_texture_locked(rendering_state);
    return false;
  }

  hr = device->CreateShaderResourceView(rendering_state.scene_texture.get(), nullptr,
                                        rendering_state.scene_srv.put());
  if (FAILED(hr)) {
    Logger().error("Failed to create overlay scene SRV, HRESULT: 0x{:08X}",
                   static_cast<unsigned int>(hr));
    release_scene_texture_locked(rendering_state);
    return false;
  }

  rendering_state.scene_size = {width, height};
  return true;
}

auto update_capture_srv_locked(core::AppState& state, wil::com_ptr<ID3D11Texture2D> texture)
    -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  if (!overlay_state.rendering.d3d_initialized || !texture) {
    return std::unexpected("Invalid rendering resources or texture");
  }

  D3D11_TEXTURE2D_DESC desc;
  texture->GetDesc(&desc);

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv_desc.Format = desc.Format;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv_desc.Texture2D.MostDetailedMip = 0;
  srv_desc.Texture2D.MipLevels = 1;

  HRESULT hr = overlay_state.rendering.d3d_context.device->CreateShaderResourceView(
      texture.get(), &srv_desc, overlay_state.rendering.capture_srv.put());
  if (FAILED(hr)) {
    auto error_msg = std::format("Failed to create shader resource view, HRESULT: 0x{:08X}",
                                 static_cast<unsigned int>(hr));
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  }

  overlay_state.rendering.capture_srv_source = texture.get();
  return {};
}

auto update_vertex_buffer_for_letterbox_locked(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& d3d_context = overlay_state.rendering.d3d_context;
  auto& shader_resources = overlay_state.rendering.shader_resources;

  float left = -1.0f, right = 1.0f, top = 1.0f, bottom = -1.0f;

  if (overlay_state.window.use_letterbox_mode) {
    auto [content_left, content_top, content_width, content_height] =
        geometry::calculate_letterbox_area(
            overlay_state.window.screen_width, overlay_state.window.screen_height,
            overlay_state.window.cached_game_width, overlay_state.window.cached_game_height);

    // 将像素坐标转换为标准化设备坐标(-1到1)；Direct3D Y 轴向上，窗口坐标 Y 轴向下。
    left = (content_left * 2.0f / overlay_state.window.screen_width) - 1.0f;
    right = ((content_left + content_width) * 2.0f / overlay_state.window.screen_width) - 1.0f;
    top = 1.0f - (content_top * 2.0f / overlay_state.window.screen_height);
    bottom = 1.0f - ((content_top + content_height) * 2.0f / overlay_state.window.screen_height);
  }

  Vertex vertices[] = {
      {left, bottom, 0.0f, 1.0f},   // 左下
      {left, top, 0.0f, 0.0f},      // 左上
      {right, bottom, 1.0f, 1.0f},  // 右下
      {right, top, 1.0f, 0.0f},     // 右上
  };

  d3d_context.context->UpdateSubresource(shader_resources.vertex_buffer.get(), 0, nullptr, vertices,
                                         0, 0);
}

auto draw_game_quad_locked(core::AppState& state, ID3D11RenderTargetView* target_rtv,
                           const float clear_color[4], bool use_alpha_blend) -> void {
  auto& overlay_state = *state.overlay;
  auto& d3d_context = overlay_state.rendering.d3d_context;
  auto& shader_resources = overlay_state.rendering.shader_resources;
  auto& rendering_state = overlay_state.rendering;

  d3d_context.context->ClearRenderTargetView(target_rtv, clear_color);
  d3d_context.context->OMSetRenderTargets(1, &target_rtv, nullptr);

  update_vertex_buffer_for_letterbox_locked(state);

  D3D11_VIEWPORT viewport = {};
  viewport.Width = static_cast<float>(overlay_state.window.window_width);
  viewport.Height = static_cast<float>(overlay_state.window.window_height);
  viewport.MinDepth = 0.0f;
  viewport.MaxDepth = 1.0f;
  d3d_context.context->RSSetViewports(1, &viewport);

  d3d_context.context->VSSetShader(shader_resources.vertex_shader.get(), nullptr, 0);
  d3d_context.context->PSSetShader(shader_resources.pixel_shader.get(), nullptr, 0);
  d3d_context.context->IASetInputLayout(shader_resources.input_layout.get());

  UINT stride = sizeof(Vertex);
  UINT offset = 0;
  ID3D11Buffer* vertex_buffer = shader_resources.vertex_buffer.get();
  d3d_context.context->IASetVertexBuffers(0, 1, &vertex_buffer, &stride, &offset);
  d3d_context.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

  if (rendering_state.capture_srv) {
    ID3D11ShaderResourceView* srv = rendering_state.capture_srv.get();
    d3d_context.context->PSSetShaderResources(0, 1, &srv);
  }
  if (shader_resources.sampler) {
    ID3D11SamplerState* sampler = shader_resources.sampler.get();
    d3d_context.context->PSSetSamplers(0, 1, &sampler);
  }

  if (use_alpha_blend && shader_resources.blend_state) {
    float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    d3d_context.context->OMSetBlendState(shader_resources.blend_state.get(), blend_factor,
                                         0xffffffff);
  } else {
    d3d_context.context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  }

  d3d_context.context->Draw(4, 0);

  ID3D11ShaderResourceView* null_srv = nullptr;
  d3d_context.context->PSSetShaderResources(0, 1, &null_srv);
}

auto present_virtual_scene_locked(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& rendering_state = overlay_state.rendering;
  auto& d3d_context = rendering_state.d3d_context;

  if (!rendering_state.has_scene_frame || !rendering_state.scene_texture ||
      !d3d_context.swap_chain || !d3d_context.render_target) {
    return;
  }

  wil::com_ptr<ID3D11Texture2D> back_buffer;
  if (FAILED(d3d_context.swap_chain->GetBuffer(0, IID_PPV_ARGS(back_buffer.put()))) ||
      !back_buffer) {
    return;
  }

  // 把已缩放到展示屏尺寸的干净场景拷贝到后缓冲，再在后缓冲顶层绘制光标。
  d3d_context.context->CopyResource(back_buffer.get(), rendering_state.scene_texture.get());

  ID3D11RenderTargetView* back_rtv = d3d_context.render_target.get();
  d3d_context.context->OMSetRenderTargets(1, &back_rtv, nullptr);

  cursor::draw_cursor(state);

  d3d_context.swap_chain->Present(0, 0);
}

auto create_shader_resources_locked(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;

  auto result = utils::graphics::d3d::create_basic_shader_resources(
      overlay_state.rendering.d3d_context.device.get(),
      features::overlay::shaders::BASIC_VERTEX_SHADER,
      features::overlay::shaders::BASIC_PIXEL_SHADER);

  if (!result) {
    return std::unexpected(result.error());
  }

  overlay_state.rendering.shader_resources = std::move(result.value());

  Vertex vertices[] = {
      {-1.0f, -1.0f, 0.0f, 1.0f},  // 左下
      {-1.0f, 1.0f, 0.0f, 0.0f},   // 左上
      {1.0f, -1.0f, 1.0f, 1.0f},   // 右下
      {1.0f, 1.0f, 1.0f, 0.0f},    // 右上
  };

  auto vertex_buffer_result = utils::graphics::d3d::create_vertex_buffer(
      overlay_state.rendering.d3d_context.device.get(), vertices, 4, sizeof(Vertex));

  if (!vertex_buffer_result) {
    return std::unexpected(vertex_buffer_result.error());
  }

  overlay_state.rendering.shader_resources.vertex_buffer = vertex_buffer_result.value();

  return {};
}

}  // namespace

auto initialize_rendering(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  std::scoped_lock lock(overlay_state.rendering.render_mutex);

  auto d3d_result = utils::graphics::d3d::create_d3d_context(
      overlay_state.window.overlay_hwnd, overlay_state.window.window_width,
      overlay_state.window.window_height, overlay_state.enable_hdr,
      state.settings->raw.app.prefer_high_performance_gpu);

  if (!d3d_result) {
    auto error_msg = std::format("Failed to initialize D3D rendering: {}", d3d_result.error());
    Logger().error(error_msg);
    return std::unexpected(d3d_result.error());
  }

  overlay_state.rendering.d3d_context = std::move(d3d_result.value());
  Logger().info("D3D rendering initialized successfully");

  if (auto result = create_shader_resources_locked(state); !result) {
    auto error_msg = std::format("Failed to create shader resources: {}", result.error());
    Logger().error(error_msg);

    utils::graphics::d3d::cleanup_d3d_context(overlay_state.rendering.d3d_context);
    overlay_state.rendering.d3d_initialized = false;
    return std::unexpected(result.error());
  }

  if (auto cursor_result = cursor::initialize_cursor_renderer(state); !cursor_result) {
    Logger().warn("Failed to initialize overlay cursor renderer: {}", cursor_result.error());
  }

  overlay_state.rendering.d3d_initialized = true;
  Logger().info("Render states initialized successfully");

  return {};
}

auto resize_rendering(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  auto& rendering_state = overlay_state.rendering;
  std::scoped_lock lock(rendering_state.render_mutex);

  if (!rendering_state.d3d_initialized) {
    return std::unexpected("D3D not initialized");
  }

  rendering_state.resources_busy.store(true, std::memory_order_release);
  release_scene_texture_locked(rendering_state);

  auto result = utils::graphics::d3d::resize_swap_chain(rendering_state.d3d_context,
                                                        overlay_state.window.window_width,
                                                        overlay_state.window.window_height);

  rendering_state.resources_busy.store(false, std::memory_order_release);

  if (!result) {
    Logger().error("Failed to resize swap chain for overlay: {}", result.error());
    return std::unexpected("Failed to resize swap chain");
  }

  Logger().debug("Overlay rendering resized to {}x{}", overlay_state.window.window_width,
                 overlay_state.window.window_height);

  return {};
}

auto render_frame(core::AppState& state, wil::com_ptr<ID3D11Texture2D> frame_texture) -> void {
  auto& overlay_state = *state.overlay;
  auto& rendering_state = overlay_state.rendering;
  std::scoped_lock lock(rendering_state.render_mutex);

  if (!rendering_state.d3d_initialized ||
      rendering_state.resources_busy.load(std::memory_order_acquire)) {
    return;
  }

  if (rendering_state.frame_latency_object) {
    WaitForSingleObjectEx(rendering_state.frame_latency_object, 1000, TRUE);
  }

  if (rendering_state.create_new_srv || rendering_state.capture_srv_source != frame_texture.get()) {
    if (auto result = update_capture_srv_locked(state, frame_texture); result) {
      rendering_state.create_new_srv = false;
    } else {
      return;
    }
  }

  if (overlay_state.mode == OverlayMode::VirtualDisplay) {
    if (!ensure_scene_texture_locked(overlay_state)) {
      return;
    }

    const float clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    draw_game_quad_locked(state, rendering_state.scene_rtv.get(), clear_color, false);

    // 解除 scene_rtv 绑定，便于后续 XOR/单色光标着色器把 scene_srv 作为输入读取。
    ID3D11RenderTargetView* null_rtv = nullptr;
    rendering_state.d3d_context.context->OMSetRenderTargets(1, &null_rtv, nullptr);

    rendering_state.has_scene_frame = true;
    present_virtual_scene_locked(state);
    return;
  }

  const float clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  draw_game_quad_locked(state, rendering_state.d3d_context.render_target.get(), clear_color, true);

  if (auto swap_chain = rendering_state.d3d_context.swap_chain.get()) {
    swap_chain->Present(0, 0);
  }
}

auto redraw_current_frame(core::AppState& state, bool blocking) -> void {
  auto& overlay_state = *state.overlay;
  if (overlay_state.mode != OverlayMode::VirtualDisplay ||
      overlay_state.freeze_rendering.load(std::memory_order_acquire)) {
    return;
  }

  auto& rendering_state = overlay_state.rendering;
  std::unique_lock<std::mutex> lock(rendering_state.render_mutex, std::defer_lock);
  if (blocking) {
    lock.lock();
  } else if (!lock.try_lock()) {
    // 若 WGC 回调线程正在渲染新帧，它会直接画上最新光标，这里跳过本次独立重绘。
    return;
  }

  if (!rendering_state.d3d_initialized || !rendering_state.has_scene_frame ||
      rendering_state.resources_busy.load(std::memory_order_acquire) ||
      overlay_state.freeze_rendering.load(std::memory_order_acquire)) {
    return;
  }

  present_virtual_scene_locked(state);
}

auto cleanup_rendering(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& rendering_state = overlay_state.rendering;
  std::scoped_lock lock(rendering_state.render_mutex);

  rendering_state.d3d_initialized = false;
  cursor::cleanup_cursor_renderer(state);
  release_scene_texture_locked(rendering_state);

  utils::graphics::d3d::cleanup_shader_resources(rendering_state.shader_resources);
  utils::graphics::d3d::cleanup_d3d_context(rendering_state.d3d_context);

  rendering_state.frame_texture.reset();
  rendering_state.capture_srv.reset();
  rendering_state.capture_srv_source = nullptr;

  if (rendering_state.frame_latency_object) {
    CloseHandle(rendering_state.frame_latency_object);
    rendering_state.frame_latency_object = nullptr;
  }
}

}  // namespace features::overlay::rendering
