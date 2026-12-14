#pragma once

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d2d1.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "features/composition_guides/geometry.hpp"
#include "utils/graphics/d3d.hpp"

namespace features::composition_guides {

struct Layer {
  std::shared_ptr<const Options> options;
  int width{}, height{};
  UINT dpi{};
  wil::com_ptr<ID3D11ShaderResourceView> view;
  wil::com_ptr<ID3D11BlendState> blend;
};

auto paint(ID2D1RenderTarget* target, const Options& options, UINT dpi,
           D2D1_SIZE_F size) -> bool;

// 调用方持有各自的 render_mutex，使用当前内容四边形及其 UV。
auto composite(core::AppState& state, Layer& layer, HWND hwnd, int width, int height,
               const utils::graphics::d3d::D3DContext& d3d,
               const utils::graphics::d3d::ShaderResources& shaders,
               ID3D11Buffer* vertices) -> void;

}  // namespace features::composition_guides
