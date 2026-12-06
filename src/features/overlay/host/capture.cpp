#include "features/overlay/host/capture.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "core/state/runtime_info.hpp"
#include "features/overlay/host/renderer.hpp"
#include "features/overlay/host/window.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/types.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::host::capture {

namespace {

auto on_frame_arrived(core::AppState& state, utils::graphics::capture::Direct3D11CaptureFrame frame)
    -> void {
  auto& overlay_state = *state.overlay;
  auto& session = overlay_state.session;

  if (!session.running.load(std::memory_order_acquire) || !frame) {
    return;
  }

  auto content_size = frame.ContentSize();
  const int last_width = session.last_frame_width.load(std::memory_order_acquire);
  const int last_height = session.last_frame_height.load(std::memory_order_acquire);
  const bool is_transforming = session.is_transforming.load(std::memory_order_acquire);
  const bool overlay_window_shown = session.layout.overlay_window_shown;

  // last_frame_* 表示“已经被 overlay 消费并对齐过”的尺寸，
  // 而不是“最近观察到”的尺寸；否则变换收尾时会丢失真正需要应用的 resize。
  const bool size_changed =
      (content_size.Width != last_width) || (content_size.Height != last_height);

  if (size_changed) {
    // 变换流程中，已经显示过的 overlay 不提前消费过渡尺寸，等变换结束后再统一对齐。
    if (is_transforming && overlay_window_shown) {
      return;
    }

    // 变换前临时启动 overlay 时，首帧必须继续推进到 render_frame，
    // 否则 freeze_after_first_frame 不会触发，窗口变换协程也无法正常收口。
    if (is_transforming && !overlay_window_shown) {
      session.last_frame_width.store(content_size.Width, std::memory_order_release);
      session.last_frame_height.store(content_size.Height, std::memory_order_release);
    } else {
      // 捕获回调线程只负责上报尺寸变化；帧池重建与窗口尺寸应用统一收口到 overlay_hwnd 主线程。
      if (!PostMessageW(overlay_state.host.overlay_hwnd, WM_APPLY_CAPTURE_SIZE,
                        static_cast<WPARAM>(content_size.Width),
                        static_cast<LPARAM>(content_size.Height))) {
        Logger().warn("Failed to post overlay capture size update message");
      }
      return;
    }
  }

  // 冻结状态下停止渲染，但仍保留上面的尺寸变化检测。
  if (session.freeze_rendering.load(std::memory_order_acquire)) {
    return;
  }

  auto surface = frame.Surface();
  if (!surface) {
    return;
  }

  auto texture = utils::graphics::capture::get_dxgi_interface_from_object<ID3D11Texture2D>(surface);
  if (!texture) {
    return;
  }

  renderer::render_frame(state, texture);

  // 首帧渲染完成后显示叠加层窗口并按需自动冻结
  if (!session.layout.overlay_window_shown) {
    if (auto result = window::show_overlay_window_first_time(state); !result) {
      return;
    }

    session.layout.overlay_window_shown = true;

    if (session.freeze_after_first_frame.load(std::memory_order_acquire)) {
      session.freeze_rendering.store(true, std::memory_order_release);
      Logger().debug("First frame rendered, overlay frozen for transform");
    }
  }
}

}  // namespace

auto initialize_capture(core::AppState& state, HWND target_window, int width, int height)
    -> std::expected<void, std::string> {
  if (!target_window || !IsWindow(target_window)) {
    return std::unexpected("Invalid target window");
  }

  if (!state.runtime_info->is_capture_supported) {
    return std::unexpected("Capture not supported on this system");
  }

  auto& overlay_state = *state.overlay;
  auto& host = overlay_state.host;
  if (!host.d3d_initialized) {
    return std::unexpected("D3D not initialized");
  }

  // 启动新会话前清理可能残留的已停机捕获资源
  utils::graphics::capture::cleanup_capture_session(host.capture_session);

  auto winrt_device_result =
      utils::graphics::capture::create_winrt_device(host.d3d_context.device.get());
  if (!winrt_device_result) {
    Logger().error("Failed to create WinRT device for capture");
    return std::unexpected("Failed to create WinRT device");
  }

  auto frame_callback = [&state](utils::graphics::capture::Direct3D11CaptureFrame frame) {
    on_frame_arrived(state, frame);
  };

  utils::graphics::capture::CaptureSessionOptions capture_options;
  // MoveWindow 由物理屏原生光标显示，VirtualDisplay 由 D3D11 自绘光标，均不开启 WGC 光标捕获。
  capture_options.capture_cursor = false;
  if (host.enable_hdr) {
    capture_options.pixel_format =
        winrt::Windows::Graphics::DirectX::DirectXPixelFormat::R16G16B16A16Float;
  }

  auto session_result = utils::graphics::capture::create_capture_session(
      target_window, winrt_device_result.value(), width, height, frame_callback, 1,
      capture_options);
  if (!session_result) {
    Logger().error("Failed to create capture session");
    return std::unexpected("Failed to create capture session");
  }

  host.capture_session = std::move(session_result.value());
  overlay_state.session.last_frame_width.store(width, std::memory_order_release);
  overlay_state.session.last_frame_height.store(height, std::memory_order_release);

  Logger().info("Capture system initialized successfully");
  return {};
}

auto start_capture(core::AppState& state) -> std::expected<void, std::string> {
  auto start_result = utils::graphics::capture::start_capture(state.overlay->host.capture_session);
  if (!start_result) {
    Logger().error("Failed to start capture");
    return std::unexpected("Failed to start capture");
  }

  Logger().debug("Capture started successfully");
  return {};
}

auto stop_capture(core::AppState& state) -> void {
  utils::graphics::capture::stop_capture(state.overlay->host.capture_session);
  Logger().debug("Capture stopped");
}

auto cleanup_capture(core::AppState& state) -> void {
  utils::graphics::capture::cleanup_capture_session(state.overlay->host.capture_session);
  Logger().info("Capture resources cleaned up");
}

}  // namespace features::overlay::host::capture
