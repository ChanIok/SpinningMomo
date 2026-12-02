#include "features/overlay/capture.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "core/state/app_state.hpp"
#include "core/state/runtime_info.hpp"
#include "features/overlay/geometry.hpp"
#include "features/overlay/interaction.hpp"
#include "features/overlay/overlay.hpp"
#include "features/overlay/rendering.hpp"
#include "features/overlay/state.hpp"
#include "features/overlay/window.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/logger/logger.hpp"

namespace features::overlay::capture {

auto on_frame_arrived(core::AppState& state, utils::graphics::capture::Direct3D11CaptureFrame frame)
    -> void {
  if (!state.overlay->running.load(std::memory_order_acquire) || !frame) {
    return;
  }

  // 检查帧大小是否发生变化
  auto content_size = frame.ContentSize();
  const auto last_width =
      state.overlay->capture_state.last_frame_width.load(std::memory_order_acquire);
  const auto last_height =
      state.overlay->capture_state.last_frame_height.load(std::memory_order_acquire);
  bool is_transforming = state.overlay->is_transforming.load(std::memory_order_acquire);
  bool overlay_window_shown = state.overlay->window.overlay_window_shown;

  // last_frame_* 表示“已经被 overlay 消费并对齐过”的尺寸，
  // 不是“最近观察到”的尺寸；否则变换收尾时会丢失真正需要应用的 resize。
  bool size_changed = (content_size.Width != last_width) || (content_size.Height != last_height);

  if (size_changed) {
    // 变换流程中，已经显示过的 overlay 不应提前消费新尺寸。
    // 否则变换收尾前会把 last_frame_* 污染成新值，解冻后就丢失真正的 resize。
    if (is_transforming && overlay_window_shown) {
      return;
    }

    // 变换前临时启动 overlay 时，首帧必须继续推进到 render_frame，
    // 否则 freeze_after_first_frame 永远不会生效，窗口变换协程也无法正常收口。
    // 因此这里只更新 last_frame_*，把真正的显示与冻结交给下面的渲染路径。
    if (is_transforming && !overlay_window_shown) {
      state.overlay->capture_state.last_frame_width.store(content_size.Width,
                                                          std::memory_order_release);
      state.overlay->capture_state.last_frame_height.store(content_size.Height,
                                                           std::memory_order_release);
    } else {
      // 捕获回调线程只负责上报尺寸变化；帧池重建与窗口尺寸应用统一收口到 overlay 窗口线程。
      if (!PostMessageW(state.overlay->window.overlay_hwnd, WM_APPLY_CAPTURE_SIZE,
                        static_cast<WPARAM>(content_size.Width),
                        static_cast<LPARAM>(content_size.Height))) {
        Logger().warn("Failed to post overlay capture size update message");
      }
      return;
    }
  }

  // 冻结状态下不处理渲染，但仍要允许上面的尺寸变化检测继续工作。
  if (state.overlay->freeze_rendering.load(std::memory_order_acquire)) {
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

  // 触发渲染
  rendering::render_frame(state, texture);

  // 首次渲染时显示叠加层窗口
  if (!state.overlay->window.overlay_window_shown) {
    auto result = window::show_overlay_window_first_time(state);
    if (!result) {
      return;
    }

    state.overlay->window.overlay_window_shown = true;

    // direct-start 不一定会再收到一次前台切换事件；
    // 首次显示后主动同步一次焦点状态，确保任务栏压制与窗口层级立即进入正确状态。
    features::overlay::interaction::refresh_focus_state(state);
    if (state.overlay->mode == OverlayMode::MoveWindow &&
        state.overlay->interaction.is_game_focused) {
      features::overlay::interaction::suppress_taskbar_redraw(state);
    }

    // 首帧后自动冻结（用于窗口变换场景）
    if (state.overlay->freeze_after_first_frame.load(std::memory_order_acquire)) {
      state.overlay->freeze_rendering.store(true, std::memory_order_release);
      Logger().debug("First frame rendered, overlay frozen for transform");
    }
  }
}

auto initialize_capture(core::AppState& state, HWND target_window, int width, int height)
    -> std::expected<void, std::string> {
  if (!target_window || !IsWindow(target_window)) {
    return std::unexpected("Invalid target window");
  }

  // 检查是否支持捕获
  if (!state.runtime_info->is_capture_supported) {
    return std::unexpected("Capture not supported on this system");
  }

  // 确保渲染系统已初始化
  auto& overlay_state = *state.overlay;
  if (!overlay_state.rendering.d3d_initialized) {
    return std::unexpected("D3D not initialized");
  }

  // 创建WinRT设备
  auto winrt_device_result = utils::graphics::capture::create_winrt_device(
      overlay_state.rendering.d3d_context.device.get());
  if (!winrt_device_result) {
    Logger().error("Failed to create WinRT device for capture");
    return std::unexpected("Failed to create WinRT device");
  }

  // 创建帧回调
  auto frame_callback = [&state](utils::graphics::capture::Direct3D11CaptureFrame frame) {
    on_frame_arrived(state, frame);
  };

  utils::graphics::capture::CaptureSessionOptions capture_options;
  // MoveWindow 模式由物理屏原生光标显示，VirtualDisplay 模式由叠加层 D3D11 自绘光标，均不开启 WGC
  // 光标捕获。
  capture_options.capture_cursor = false;
  if (overlay_state.enable_hdr) {
    capture_options.pixel_format =
        winrt::Windows::Graphics::DirectX::DirectXPixelFormat::R16G16B16A16Float;
  }

  // 创建捕获会话
  auto session_result = utils::graphics::capture::create_capture_session(
      target_window, winrt_device_result.value(), width, height, frame_callback, 1,
      capture_options);

  if (!session_result) {
    Logger().error("Failed to create capture session");
    return std::unexpected("Failed to create capture session");
  }

  overlay_state.capture_state.session = std::move(session_result.value());
  overlay_state.capture_state.last_frame_width.store(width, std::memory_order_release);
  overlay_state.capture_state.last_frame_height.store(height, std::memory_order_release);

  Logger().info("Capture system initialized successfully");
  return {};
}

auto start_capture(core::AppState& state) -> std::expected<void, std::string> {
  auto& session = state.overlay->capture_state.session;

  auto start_result = utils::graphics::capture::start_capture(session);
  if (!start_result) {
    Logger().error("Failed to start capture");
    return std::unexpected("Failed to start capture");
  }

  Logger().debug("Capture started successfully");
  return {};
}

auto stop_capture(core::AppState& state) -> void {
  auto& session = state.overlay->capture_state.session;

  utils::graphics::capture::stop_capture(session);
  Logger().debug("Capture stopped");
}

auto cleanup_capture(core::AppState& state) -> void {
  auto& session = state.overlay->capture_state.session;

  utils::graphics::capture::cleanup_capture_session(session);
  Logger().info("Capture resources cleaned up");
}

}  // namespace features::overlay::capture
