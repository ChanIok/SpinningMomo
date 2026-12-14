#include "features/composition_guides/rendering.hpp"

#include "vendor/std.hpp"

#include "vendor/windows/d2d1.hpp"
#include "vendor/windows/d3d11.hpp"

#include "features/composition_guides/state.hpp"
#include "utils/logger/logger.hpp"

namespace features::composition_guides {
namespace {

auto create_layer(Layer& layer, ID3D11Device* device) -> bool {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = layer.width;
  desc.Height = layer.height;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  wil::com_ptr<ID3D11Texture2D> texture;
  wil::com_ptr<IDXGISurface> surface;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, texture.put())) ||
      FAILED(texture->QueryInterface(IID_PPV_ARGS(surface.put())))) return false;

  // WGC 回调线程不能使用 UI 线程的单线程工厂。仅重建缓存时创建临时绘制资源。
  wil::com_ptr<ID2D1Factory> factory;
  wil::com_ptr<ID2D1RenderTarget> target;
  auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(desc.Format, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.put())) ||
      FAILED(factory->CreateDxgiSurfaceRenderTarget(surface.get(), &props, target.put())) ||
      !paint(target.get(), *layer.options, layer.dpi, target->GetSize())) return false;

  D3D11_BLEND_DESC blend{};
  auto& rt = blend.RenderTarget[0];
  rt.BlendEnable = TRUE;
  rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
  rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  return SUCCEEDED(device->CreateBlendState(&blend, layer.blend.put())) &&
         SUCCEEDED(device->CreateShaderResourceView(texture.get(), nullptr, layer.view.put()));
}

}  // namespace

auto paint(ID2D1RenderTarget* target, const Options& options, UINT dpi,
           D2D1_SIZE_F size) -> bool {
  const auto layout = calculate_layout(options, size.width, size.height);
  const auto& f = layout.frame;
  const auto frame = D2D1::RectF(f.left, f.top, f.right, f.bottom);
  const float stroke = dpi / 96.f;
  wil::com_ptr<ID2D1SolidColorBrush> brush;
  if (FAILED(target->CreateSolidColorBrush(D2D1::ColorF(0u), brush.put()))) return false;

  wil::com_ptr<ID2D1PathGeometry> path;
  wil::com_ptr<ID2D1Factory> factory;
  wil::com_ptr<ID2D1GeometrySink> sink;
  target->GetFactory(factory.put());
  if (FAILED(factory->CreatePathGeometry(path.put())) || FAILED(path->Open(sink.put()))) return false;
  for (auto [a, b] : layout.lines) {
    sink->BeginFigure({a.x, a.y}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine({b.x, b.y});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
  }
  if (!layout.spiral.empty()) {
    const auto first = layout.spiral.front();
    sink->BeginFigure({first.x, first.y}, D2D1_FIGURE_BEGIN_HOLLOW);
    for (size_t i = 1; i < layout.spiral.size(); ++i) {
      sink->AddLine({layout.spiral[i].x, layout.spiral[i].y});
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
  }
  if (FAILED(sink->Close())) return false;

  target->BeginDraw();
  target->Clear(D2D1::ColorF(0u, 0.f));
  if (options.frame_ratio != "none") {
    brush->SetColor(D2D1::ColorF(0u, .55f));
    target->FillRectangle(D2D1::RectF(0, 0, size.width, f.top), brush.get());
    target->FillRectangle(D2D1::RectF(0, f.bottom, size.width, size.height), brush.get());
    target->FillRectangle(D2D1::RectF(0, f.top, f.left, f.bottom), brush.get());
    target->FillRectangle(D2D1::RectF(f.right, f.top, size.width, f.bottom), brush.get());
    brush->SetColor(D2D1::ColorF(0xffffffu, .8f));
    target->DrawRectangle(frame, brush.get(), stroke);
  }
  target->PushAxisAlignedClip(frame, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  brush->SetColor(D2D1::ColorF(0u, .35f));
  target->DrawGeometry(path.get(), brush.get(), 3 * stroke);
  brush->SetColor(D2D1::ColorF(0xffffffu, .65f));
  target->DrawGeometry(path.get(), brush.get(), stroke);
  target->PopAxisAlignedClip();
  return SUCCEEDED(target->EndDraw());
}

auto composite(core::AppState& state, Layer& layer, HWND hwnd, int width, int height,
               const utils::graphics::d3d::D3DContext& d3d,
               const utils::graphics::d3d::ShaderResources& shaders,
               ID3D11Buffer* vertices) -> void {
  auto options = state.composition_guides->options.load();
  if (!options || width <= 0 || height <= 0) {
    if (layer.options) layer = {};
    return;
  }
  const UINT dpi = GetDpiForWindow(hwnd);
  if (!dpi) return;
  if (options != layer.options || width != layer.width || height != layer.height || dpi != layer.dpi) {
    layer = {.options = options, .width = width, .height = height, .dpi = dpi};
    if (!create_layer(layer, d3d.device.get())) {
      Logger().warn("Failed to create composition guide texture");
      return;
    }
  }
  if (!layer.view) return;

  auto* ctx = d3d.context.get();
  const UINT stride = sizeof(float) * 4;
  const UINT offset = 0;
  ctx->IASetInputLayout(shaders.input_layout.get());
  ctx->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ctx->VSSetShader(shaders.vertex_shader.get(), nullptr, 0);
  ctx->PSSetShader(shaders.pixel_shader.get(), nullptr, 0);
  auto* sampler = shaders.sampler.get();
  ctx->PSSetSamplers(0, 1, &sampler);
  auto* srv = layer.view.get();
  ctx->PSSetShaderResources(0, 1, &srv);
  ctx->OMSetBlendState(layer.blend.get(), nullptr, 0xffffffff);
  ctx->Draw(4, 0);
  srv = nullptr;
  ctx->PSSetShaderResources(0, 1, &srv);
  ctx->OMSetBlendState(shaders.blend_state.get(), nullptr, 0xffffffff);
}

}  // namespace features::composition_guides
