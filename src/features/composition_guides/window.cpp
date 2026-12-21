#include "features/composition_guides/window.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d2d1.hpp"
#include "vendor/windows/wincodec.hpp"

#include "features/composition_guides/rendering.hpp"
#include "features/composition_guides/state.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/overlay.hpp"
#include "features/window_control/window_control.hpp"
#include "ui/shared_render_resources/shared_render_resources.hpp"
#include "ui/shared_render_resources/state.hpp"
#include "utils/logger/logger.hpp"

namespace features::composition_guides::window {
namespace {

constexpr wchar_t kClass[] = L"SpinningMomoCompositionGuides";
constexpr UINT kSync = WM_APP + 1;

// OUTOFCONTEXT 回调在安装钩子的线程执行，WinEvent 没有用户数据参数。
thread_local CompositionGuidesState* receiver{};

void CALLBACK on_event(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object, LONG child, DWORD, DWORD) {
  if (!receiver || !hwnd || hwnd == receiver->hwnd) return;
  if (event != EVENT_SYSTEM_FOREGROUND) {
    if (object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (hwnd != receiver->target && hwnd != GetForegroundWindow()) return;
  }
  PostMessageW(receiver->hwnd, kSync, event, reinterpret_cast<LPARAM>(hwnd));
}

auto repaint(core::AppState& state, const Options& options, RECT rect, RECT source,
             UINT dpi) -> bool {
  if (!ui::shared_render_resources::ensure_initialized(state)) return false;
  SIZE size{rect.right - rect.left, rect.bottom - rect.top};
  wil::com_ptr<IWICImagingFactory> factory;
  wil::com_ptr<IWICBitmap> bitmap;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(factory.put()))) ||
      FAILED(factory->CreateBitmap(size.cx, size.cy, GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapCacheOnLoad, bitmap.put()))) return false;

  wil::com_ptr<ID2D1RenderTarget> target;
  const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
  if (FAILED(state.shared_render_resources->d2d_factory->CreateWicBitmapRenderTarget(
          bitmap.get(), &props, target.put()))) return false;
  target->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(source.left),
                                                    static_cast<float>(source.top)));
  const auto full_size = D2D1::SizeF(static_cast<float>(source.right - source.left),
                                    static_cast<float>(source.bottom - source.top));
  if (!paint(target.get(), options, dpi, full_size)) return false;
  target.reset();

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = size.cx;
  info.bmiHeader.biHeight = -size.cy;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  auto dc = CreateCompatibleDC(nullptr);
  if (!dc) return false;
  auto release_dc = wil::scope_exit([&] { DeleteDC(dc); });
  void* pixels = nullptr;
  auto dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
  if (!dib) return false;
  auto release_dib = wil::scope_exit([&] { DeleteObject(dib); });
  const UINT stride = size.cx * 4;
  if (FAILED(bitmap->CopyPixels(nullptr, stride, stride * size.cy, static_cast<BYTE*>(pixels)))) {
    return false;
  }
  auto old = SelectObject(dc, dib);
  POINT position{rect.left, rect.top};
  POINT origin{};
  BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
  const bool ok = UpdateLayeredWindow(state.composition_guides->hwnd, nullptr, &position, &size,
                                      dc, &origin, 0, &blend, ULW_ALPHA) != FALSE;
  SelectObject(dc, old);
  return ok;
}

auto CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
  if (msg == WM_NCHITTEST) return HTTRANSPARENT;
  if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
  if (msg == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* state = reinterpret_cast<core::AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (state && msg == kSync) {
    auto& guides = *state->composition_guides;
    if ((wp == EVENT_SYSTEM_MINIMIZESTART || wp == EVENT_OBJECT_DESTROY) &&
        reinterpret_cast<HWND>(lp) == guides.target) {
      ShowWindow(hwnd, SW_HIDE);
      guides.target = nullptr;
      return 0;
    }
    sync(*state);
    return 0;
  }
  if (msg == WM_DPICHANGED || msg == WM_DISPLAYCHANGE) {
    PostMessageW(hwnd, kSync, 0, 0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

auto create(core::AppState& state) -> bool {
  auto& guides = *state.composition_guides;
  WNDCLASSW wc{};
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpfnWndProc = window_proc;
  wc.lpszClassName = kClass;
  if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
  guides.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                                   WS_EX_TOOLWINDOW,
                               kClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, &state);
  if (!guides.hwnd) return false;
  receiver = &guides;
  auto hook = [](DWORD first, DWORD last) {
    return SetWinEventHook(first, last, nullptr, on_event, 0, 0, WINEVENT_OUTOFCONTEXT);
  };
  guides.foreground = hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
  guides.location = hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);
  guides.minimize = hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
  guides.name_change = hook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE);
  guides.destroy = hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY);
  if (!guides.foreground || !guides.location || !guides.minimize || !guides.name_change ||
      !guides.destroy) {
    destroy(state);
    return false;
  }
  return true;
}

}  // namespace

auto sync(core::AppState& state) -> void {
  auto& guides = *state.composition_guides;
  auto options = guides.options.load();
  if (!options) return;
  if (overlay::is_running(state) || guides.title.empty()) {
    destroy(state);
    return;
  }
  if (!guides.hwnd && !create(state)) {
    Logger().error("Failed to initialize composition guide window");
    return;
  }
  HWND game = GetForegroundWindow();
  auto rect = overlay::geometry::get_target_client_rect_screen(game);
  if (!rect || IsIconic(game) || !IsWindowVisible(game) ||
      window_control::get_window_title(game).value_or(L"") != guides.title) {
    guides.target = nullptr;
    ShowWindow(guides.hwnd, SW_HIDE);
    return;
  }
  guides.target = game;
  const LONG x = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const LONG y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const RECT desktop{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                     y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
  RECT visible{};
  if (!IntersectRect(&visible, &desktop, &*rect)) {
    ShowWindow(guides.hwnd, SW_HIDE);
    return;
  }
  // 位图仅覆盖可见部分，构图坐标仍以完整客户区为准。
  RECT source = *rect;
  OffsetRect(&source, -visible.left, -visible.top);
  const UINT dpi = GetDpiForWindow(game);
  if (!dpi || dpi != guides.dpi || !EqualRect(&source, &guides.source) ||
      visible.right - visible.left != guides.size.cx ||
      visible.bottom - visible.top != guides.size.cy) {
    if (!dpi || !repaint(state, *options, visible, source, dpi)) {
      ShowWindow(guides.hwnd, SW_HIDE);
      Logger().warn("Failed to paint composition guides");
      return;
    }
    guides.size = {visible.right - visible.left, visible.bottom - visible.top};
    guides.source = source;
    guides.dpi = dpi;
  }
  SetWindowPos(guides.hwnd, HWND_TOPMOST, visible.left, visible.top, 0, 0,
               SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

auto destroy(core::AppState& state) -> void {
  auto& guides = *state.composition_guides;
  receiver = nullptr;
  for (auto hook : {&guides.foreground, &guides.location, &guides.minimize,
                    &guides.name_change, &guides.destroy}) {
    if (*hook) UnhookWinEvent(std::exchange(*hook, nullptr));
  }
  if (guides.hwnd) DestroyWindow(std::exchange(guides.hwnd, nullptr));
  guides.target = nullptr;
  guides.dpi = 0;
}

}  // namespace features::composition_guides::window
