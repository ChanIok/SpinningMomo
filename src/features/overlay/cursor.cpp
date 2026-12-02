#include "features/overlay/cursor.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/shaders.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "utils/graphics/d3d.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::cursor {

namespace {

constexpr size_t kMaxCachedCursors = 64;
constexpr float kDefaultHdrSdrWhiteScale = 2.5f;  // 200 nits / 80 nits
constexpr float kD3d11Float32Max = 3.402823466e+38f;

struct alignas(16) CursorConstants {
  float sdr_white_scale = 1.0f;
  float is_hdr = 0.0f;
  float pad[2] = {0.0f, 0.0f};
};

auto query_sdr_white_scale(HWND overlay_hwnd, bool enable_hdr) -> float {
  if (!enable_hdr) {
    return 1.0f;
  }

  HMONITOR monitor = MonitorFromWindow(overlay_hwnd, MONITOR_DEFAULTTONEAREST);
  if (!monitor) {
    return kDefaultHdrSdrWhiteScale;
  }

  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(monitor, &mi)) {
    return kDefaultHdrSdrWhiteScale;
  }

  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG status = ERROR_SUCCESS;
  do {
    status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
    if (status != ERROR_SUCCESS) {
      return kDefaultHdrSdrWhiteScale;
    }
    paths.resize(path_count);
    modes.resize(mode_count);
    status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
                                modes.data(), nullptr);
  } while (status == ERROR_INSUFFICIENT_BUFFER);

  if (status != ERROR_SUCCESS) {
    return kDefaultHdrSdrWhiteScale;
  }

  paths.resize(path_count);
  for (const auto& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name{};
    source_name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source_name),
                          path.sourceInfo.adapterId, path.sourceInfo.id};
    if (DisplayConfigGetDeviceInfo(&source_name.header) != ERROR_SUCCESS) {
      continue;
    }
    if (_wcsicmp(source_name.viewGdiDeviceName, mi.szDevice) != 0) {
      continue;
    }

    DISPLAYCONFIG_SDR_WHITE_LEVEL sdr_level{};
    sdr_level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(sdr_level),
                        path.targetInfo.adapterId, path.targetInfo.id};
    if (DisplayConfigGetDeviceInfo(&sdr_level.header) == ERROR_SUCCESS &&
        sdr_level.SDRWhiteLevel > 0) {
      return std::clamp(static_cast<float>(sdr_level.SDRWhiteLevel) / 1000.0f, 1.0f, 12.5f);
    }
    break;
  }

  return kDefaultHdrSdrWhiteScale;
}

auto get_target_client_rect_screen(HWND target_window) -> std::optional<RECT> {
  if (!target_window || !IsWindow(target_window)) {
    return std::nullopt;
  }

  RECT client_rect{};
  if (!GetClientRect(target_window, &client_rect)) {
    return std::nullopt;
  }

  POINT top_left{client_rect.left, client_rect.top};
  POINT bottom_right{client_rect.right, client_rect.bottom};
  if (!ClientToScreen(target_window, &top_left) || !ClientToScreen(target_window, &bottom_right)) {
    return std::nullopt;
  }

  if (bottom_right.x <= top_left.x || bottom_right.y <= top_left.y) {
    return std::nullopt;
  }

  return RECT{
      .left = top_left.x,
      .top = top_left.y,
      .right = bottom_right.x,
      .bottom = bottom_right.y,
  };
}

auto create_pixel_shader(ID3D11Device* device, const std::string& hlsl)
    -> std::expected<wil::com_ptr<ID3D11PixelShader>, std::string> {
  auto blob_result = utils::graphics::d3d::compile_shader(hlsl, "main", "ps_4_0");
  if (!blob_result) {
    return std::unexpected(blob_result.error());
  }

  wil::com_ptr<ID3D11PixelShader> ps;
  HRESULT hr = device->CreatePixelShader((*blob_result)->GetBufferPointer(),
                                         (*blob_result)->GetBufferSize(), nullptr, ps.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create cursor pixel shader, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }
  return ps;
}

auto resolve_cursor_texture(core::AppState& state, HCURSOR hcursor) -> const CursorTextureEntry* {
  auto& overlay_state = *state.overlay;
  auto& cursor_state = overlay_state.rendering.cursor;

  if (auto it = cursor_state.cache.find(hcursor); it != cursor_state.cache.end()) {
    return &it->second;
  }

  // 防止动态生成句柄的程序导致纹理缓存无限增长。
  if (cursor_state.cache.size() >= kMaxCachedCursors) {
    cursor_state.cache.clear();
  }

  ICONINFO icon_info{};
  if (!GetIconInfo(hcursor, &icon_info)) {
    return nullptr;
  }
  wil::unique_hbitmap color_bmp(icon_info.hbmColor);
  wil::unique_hbitmap mask_bmp(icon_info.hbmMask);

  if (!icon_info.hbmMask) {
    return nullptr;
  }

  BITMAP bmp{};
  if (!GetObjectW(icon_info.hbmMask, sizeof(bmp), &bmp) || bmp.bmWidth <= 0 || bmp.bmHeight <= 0) {
    return nullptr;
  }

  const int width = bmp.bmWidth;
  const int raw_height = bmp.bmHeight;
  const int height = icon_info.hbmColor ? raw_height : (raw_height / 2);
  if (height <= 0) {
    return nullptr;
  }

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = width;
  bi.bmiHeader.biHeight = -raw_height;  // 自顶向下
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  bi.bmiHeader.biSizeImage = static_cast<DWORD>(width * raw_height * 4);

  HDC screen_dc = GetDC(nullptr);
  if (!screen_dc) {
    return nullptr;
  }
  auto dc_guard = wil::scope_exit([screen_dc]() { ReleaseDC(nullptr, screen_dc); });

  std::vector<uint8_t> pixels(bi.bmiHeader.biSizeImage);
  if (GetDIBits(screen_dc, icon_info.hbmColor ? icon_info.hbmColor : icon_info.hbmMask, 0,
                static_cast<UINT>(raw_height), pixels.data(), &bi, DIB_RGB_COLORS) != raw_height) {
    return nullptr;
  }

  CursorTextureEntry entry{
      .hotspot = {static_cast<LONG>(icon_info.xHotspot), static_cast<LONG>(icon_info.yHotspot)},
      .size = {width, height},
  };

  const bool enable_hdr = overlay_state.enable_hdr;
  DXGI_FORMAT texture_format =
      enable_hdr ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
  UINT row_pitch = static_cast<UINT>(width * 4);

  if (icon_info.hbmColor) {
    bool has_alpha = false;
    for (size_t i = 3; i < pixels.size(); i += 4) {
      if (pixels[i] != 0) {
        has_alpha = true;
        break;
      }
    }

    if (has_alpha) {
      // 标准 32 位 BGRA 光标：转为直线 RGBA，交给硬件 SRGB 采样与标准 Alpha 混合。
      entry.type = CursorTextureType::Color;
      for (size_t i = 0; i < pixels.size(); i += 4) {
        std::swap(pixels[i], pixels[i + 2]);
      }
    } else {
      // 彩色掩码光标：读取 AND 掩码判断是否包含反色（XOR）像素。
      std::vector<uint8_t> mask_pixels(bi.bmiHeader.biSizeImage);
      if (GetDIBits(screen_dc, icon_info.hbmMask, 0, static_cast<UINT>(raw_height),
                    mask_pixels.data(), &bi, DIB_RGB_COLORS) != raw_height) {
        return nullptr;
      }

      bool can_convert_to_color = true;
      for (size_t i = 0; i < pixels.size(); i += 4) {
        if (mask_pixels[i] != 0 && (pixels[i] != 0 || pixels[i + 1] != 0 || pixels[i + 2] != 0)) {
          can_convert_to_color = false;
          break;
        }
      }

      if (can_convert_to_color) {
        entry.type = CursorTextureType::Color;
        for (size_t i = 0; i < pixels.size(); i += 4) {
          if (mask_pixels[i] == 0) {
            std::swap(pixels[i], pixels[i + 2]);
            pixels[i + 3] = 255;
          } else {
            pixels[i] = 0;
            pixels[i + 1] = 0;
            pixels[i + 2] = 0;
            pixels[i + 3] = 0;
          }
        }
      } else {
        // 含 XOR 像素时保持原始 sRGB UNORM 供着色器按位异或计算。
        entry.type = CursorTextureType::MaskedColor;
        texture_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        for (size_t i = 0; i < pixels.size(); i += 4) {
          std::swap(pixels[i], pixels[i + 2]);
          pixels[i + 3] = mask_pixels[i];
        }
      }
    }
  } else {
    // 单色光标：上半部分为 AND 掩码，下半部分为 XOR 掩码。
    const size_t half_bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    bool can_convert_to_color = true;
    for (size_t i = 0; i < half_bytes; i += 4) {
      if (pixels[i] != 0 && pixels[i + half_bytes] != 0) {
        can_convert_to_color = false;
        break;
      }
    }

    if (can_convert_to_color) {
      entry.type = CursorTextureType::Color;
      for (size_t i = 0; i < half_bytes; i += 4) {
        if (pixels[i] == 0) {
          const uint8_t value = (pixels[i + half_bytes] == 0) ? 0 : 255;
          pixels[i] = value;
          pixels[i + 1] = value;
          pixels[i + 2] = value;
          pixels[i + 3] = 255;
        } else {
          pixels[i] = 0;
          pixels[i + 1] = 0;
          pixels[i + 2] = 0;
          pixels[i + 3] = 0;
        }
      }
    } else {
      entry.type = CursorTextureType::Monochrome;
      texture_format = DXGI_FORMAT_R8G8_UNORM;
      row_pitch = static_cast<UINT>(width * 2);
      uint8_t* dst = pixels.data();
      for (size_t i = 0; i < half_bytes; i += 4) {
        *dst++ = pixels[i];               // AND
        *dst++ = pixels[i + half_bytes];  // XOR
      }
    }
  }

  ID3D11Device* device = overlay_state.rendering.d3d_context.device.get();
  D3D11_TEXTURE2D_DESC tex_desc{};
  tex_desc.Width = static_cast<UINT>(width);
  tex_desc.Height = static_cast<UINT>(height);
  tex_desc.MipLevels = 1;
  tex_desc.ArraySize = 1;
  tex_desc.Format = texture_format;
  tex_desc.SampleDesc.Count = 1;
  tex_desc.Usage = D3D11_USAGE_IMMUTABLE;
  tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

  D3D11_SUBRESOURCE_DATA init_data{};
  init_data.pSysMem = pixels.data();
  init_data.SysMemPitch = row_pitch;

  wil::com_ptr<ID3D11Texture2D> texture;
  HRESULT hr = device->CreateTexture2D(&tex_desc, &init_data, texture.put());
  if (FAILED(hr)) {
    Logger().warn("Failed to create cursor texture, HRESULT: 0x{:08X}",
                  static_cast<unsigned int>(hr));
    return nullptr;
  }

  hr = device->CreateShaderResourceView(texture.get(), nullptr, entry.srv.put());
  if (FAILED(hr)) {
    Logger().warn("Failed to create cursor SRV, HRESULT: 0x{:08X}", static_cast<unsigned int>(hr));
    return nullptr;
  }

  auto [it, _] = cursor_state.cache.emplace(hcursor, std::move(entry));
  return &it->second;
}

}  // namespace

auto initialize_cursor_renderer(core::AppState& state) -> std::expected<void, std::string> {
  auto& overlay_state = *state.overlay;
  auto& cursor_state = overlay_state.rendering.cursor;
  ID3D11Device* device = overlay_state.rendering.d3d_context.device.get();
  if (!device) {
    return std::unexpected("D3D device is null");
  }

  cleanup_cursor_renderer(state);

  auto vb_result =
      utils::graphics::d3d::create_vertex_buffer(device, nullptr, 4, sizeof(Vertex), true);
  if (!vb_result) {
    return std::unexpected(vb_result.error());
  }
  cursor_state.vertex_buffer = std::move(*vb_result);

  cursor_state.sdr_white_scale =
      query_sdr_white_scale(overlay_state.window.overlay_hwnd, overlay_state.enable_hdr);
  const CursorConstants constants{
      .sdr_white_scale = cursor_state.sdr_white_scale,
      .is_hdr = overlay_state.enable_hdr ? 1.0f : 0.0f,
  };

  D3D11_BUFFER_DESC cb_desc{};
  cb_desc.Usage = D3D11_USAGE_IMMUTABLE;
  cb_desc.ByteWidth = sizeof(CursorConstants);
  cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

  D3D11_SUBRESOURCE_DATA cb_init{};
  cb_init.pSysMem = &constants;
  HRESULT hr = device->CreateBuffer(&cb_desc, &cb_init, cursor_state.constant_buffer.put());
  if (FAILED(hr)) {
    cleanup_cursor_renderer(state);
    return std::unexpected(std::format("Failed to create cursor constant buffer, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }

  D3D11_SAMPLER_DESC sampler_desc{};
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sampler_desc.MinLOD = 0.0f;
  sampler_desc.MaxLOD = kD3d11Float32Max;
  hr = device->CreateSamplerState(&sampler_desc, cursor_state.point_sampler.put());
  if (FAILED(hr)) {
    cleanup_cursor_renderer(state);
    return std::unexpected(std::format("Failed to create cursor point sampler, HRESULT: 0x{:08X}",
                                       static_cast<unsigned int>(hr)));
  }

  auto color_ps = create_pixel_shader(device, shaders::CURSOR_COLOR_PIXEL_SHADER);
  if (!color_ps) {
    cleanup_cursor_renderer(state);
    return std::unexpected(color_ps.error());
  }
  cursor_state.color_ps = std::move(*color_ps);

  auto masked_ps = create_pixel_shader(device, shaders::CURSOR_MASKED_PIXEL_SHADER);
  if (!masked_ps) {
    cleanup_cursor_renderer(state);
    return std::unexpected(masked_ps.error());
  }
  cursor_state.masked_ps = std::move(*masked_ps);

  auto mono_ps = create_pixel_shader(device, shaders::CURSOR_MONOCHROME_PIXEL_SHADER);
  if (!mono_ps) {
    cleanup_cursor_renderer(state);
    return std::unexpected(mono_ps.error());
  }
  cursor_state.monochrome_ps = std::move(*mono_ps);

  cursor_state.initialized = true;
  Logger().debug("Overlay cursor renderer initialized (hdr={}, sdr_white_scale={:.2f})",
                 overlay_state.enable_hdr, cursor_state.sdr_white_scale);
  return {};
}

auto cleanup_cursor_renderer(core::AppState& state) -> void {
  auto& cursor_state = state.overlay->rendering.cursor;
  cursor_state.initialized = false;
  cursor_state.cache.clear();
  cursor_state.vertex_buffer.reset();
  cursor_state.constant_buffer.reset();
  cursor_state.point_sampler.reset();
  cursor_state.color_ps.reset();
  cursor_state.masked_ps.reset();
  cursor_state.monochrome_ps.reset();
  cursor_state.sdr_white_scale = 1.0f;
}

auto draw_cursor(core::AppState& state) -> void {
  auto& overlay_state = *state.overlay;
  auto& rendering_state = overlay_state.rendering;
  auto& cursor_state = rendering_state.cursor;

  if (overlay_state.mode != OverlayMode::VirtualDisplay ||
      !overlay_state.virtual_display.draw_cursor.load(std::memory_order_acquire) ||
      !cursor_state.initialized) {
    return;
  }

  const int window_width = overlay_state.window.window_width;
  const int window_height = overlay_state.window.window_height;
  if (window_width <= 0 || window_height <= 0) {
    return;
  }

  CURSORINFO ci{};
  ci.cbSize = sizeof(ci);
  if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) {
    return;
  }

  auto game_rect = get_target_client_rect_screen(overlay_state.window.target_window);
  if (!game_rect) {
    return;
  }

  const LONG game_w = game_rect->right - game_rect->left;
  const LONG game_h = game_rect->bottom - game_rect->top;
  if (game_w <= 0 || game_h <= 0) {
    return;
  }

  int content_left = 0;
  int content_top = 0;
  int content_width = window_width;
  int content_height = window_height;
  if (overlay_state.window.use_letterbox_mode && overlay_state.window.cached_game_width > 0 &&
      overlay_state.window.cached_game_height > 0) {
    std::tie(content_left, content_top, content_width, content_height) =
        geometry::calculate_letterbox_area(
            overlay_state.window.screen_width, overlay_state.window.screen_height,
            overlay_state.window.cached_game_width, overlay_state.window.cached_game_height);
    if (content_width <= 0 || content_height <= 0) {
      return;
    }
  }

  const double rel_x =
      (game_w > 1)
          ? std::clamp((ci.ptScreenPos.x - game_rect->left) / static_cast<double>(game_w - 1), 0.0,
                       1.0)
          : 0.5;
  const double rel_y =
      (game_h > 1)
          ? std::clamp((ci.ptScreenPos.y - game_rect->top) / static_cast<double>(game_h - 1), 0.0,
                       1.0)
          : 0.5;

  const LONG local_x =
      content_left + static_cast<LONG>(std::lround(rel_x * std::max(0, content_width - 1)));
  const LONG local_y =
      content_top + static_cast<LONG>(std::lround(rel_y * std::max(0, content_height - 1)));

  const CursorTextureEntry* entry = resolve_cursor_texture(state, ci.hCursor);
  if (!entry || !entry->srv) {
    return;
  }

  if (entry->type != CursorTextureType::Color && !rendering_state.scene_srv) {
    return;
  }

  const float left_px = static_cast<float>(local_x - entry->hotspot.x);
  const float top_px = static_cast<float>(local_y - entry->hotspot.y);
  const float right_px = left_px + static_cast<float>(entry->size.cx);
  const float bottom_px = top_px + static_cast<float>(entry->size.cy);
  if (right_px <= 0.0f || bottom_px <= 0.0f || left_px >= static_cast<float>(window_width) ||
      top_px >= static_cast<float>(window_height)) {
    return;
  }

  const float inv_w = 2.0f / static_cast<float>(window_width);
  const float inv_h = 2.0f / static_cast<float>(window_height);
  const float ndc_left = left_px * inv_w - 1.0f;
  const float ndc_right = right_px * inv_w - 1.0f;
  const float ndc_top = 1.0f - top_px * inv_h;
  const float ndc_bottom = 1.0f - bottom_px * inv_h;

  ID3D11DeviceContext* context = rendering_state.d3d_context.context.get();
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(
          context->Map(cursor_state.vertex_buffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    return;
  }

  const Vertex vertices[4] = {
      {ndc_left, ndc_bottom, 0.0f, 1.0f},   // 左下
      {ndc_left, ndc_top, 0.0f, 0.0f},      // 左上
      {ndc_right, ndc_bottom, 1.0f, 1.0f},  // 右下
      {ndc_right, ndc_top, 1.0f, 0.0f},     // 右上
  };
  std::memcpy(mapped.pData, vertices, sizeof(vertices));
  context->Unmap(cursor_state.vertex_buffer.get(), 0);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(window_width);
  viewport.Height = static_cast<float>(window_height);
  viewport.MinDepth = 0.0f;
  viewport.MaxDepth = 1.0f;
  context->RSSetViewports(1, &viewport);

  auto& basic_shaders = rendering_state.shader_resources;
  context->VSSetShader(basic_shaders.vertex_shader.get(), nullptr, 0);
  context->IASetInputLayout(basic_shaders.input_layout.get());

  UINT stride = sizeof(Vertex);
  UINT offset = 0;
  ID3D11Buffer* vb = cursor_state.vertex_buffer.get();
  context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

  ID3D11Buffer* cb = cursor_state.constant_buffer.get();
  context->PSSetConstantBuffers(0, 1, &cb);

  ID3D11SamplerState* sampler = cursor_state.point_sampler.get();
  context->PSSetSamplers(0, 1, &sampler);

  if (entry->type == CursorTextureType::Color) {
    context->PSSetShader(cursor_state.color_ps.get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = {entry->srv.get(), nullptr};
    context->PSSetShaderResources(0, 2, srvs);
    float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context->OMSetBlendState(basic_shaders.blend_state.get(), blend_factor, 0xffffffff);
  } else {
    context->PSSetShader(entry->type == CursorTextureType::MaskedColor
                             ? cursor_state.masked_ps.get()
                             : cursor_state.monochrome_ps.get(),
                         nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = {rendering_state.scene_srv.get(), entry->srv.get()};
    context->PSSetShaderResources(0, 2, srvs);
    context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  }

  context->Draw(4, 0);

  // 立即解绑 SRV，确保下一帧把 scene_texture 绑定为 RTV 时不触发 D3D11 资源冲突警告。
  ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
  context->PSSetShaderResources(0, 2, null_srvs);
}

}  // namespace features::overlay::cursor
