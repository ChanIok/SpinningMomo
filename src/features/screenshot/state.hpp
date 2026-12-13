#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "features/screenshot/hdr_encoder.hpp"
#include "features/screenshot/types.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/graphics/d3d.hpp"
#include "utils/graphics/photo_processing.hpp"
#include "utils/image/image.hpp"
#include "utils/timer/timeout.hpp"

namespace features::screenshot {

// 截图请求结构体
struct ScreenshotRequest {
  HWND target_window = nullptr;
  std::wstring file_path;
  std::wstring jxr_file_path;
  utils::image::ImageFormat format = utils::image::ImageFormat::PNG;
  float jpeg_quality = 1.0f;
  bool use_hdr = false;
  bool save_jxr = false;
  float hdr_target_peak_nits = 1000.0f;
  int shutter_frames = 0;
  bool capture_client_area = true;
  std::move_only_function<void(ScreenshotSaveResult result)> completion_callback;
  std::chrono::steady_clock::time_point timestamp = std::chrono::steady_clock::now();
};

// 会话信息结构体
struct SessionInfo {
  utils::graphics::capture::CaptureSession session;
  ScreenshotRequest request;
  std::optional<utils::graphics::photo_processing::AverageAccumulator> average_accumulator;
  std::chrono::steady_clock::time_point created_time = std::chrono::steady_clock::now();
};

// 截图系统状态
struct ScreenshotState {
  // D3D资源
  std::optional<utils::graphics::d3d::D3DContext> d3d_context;
  winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrt_device{nullptr};
  bool d3d_initialized = false;

  // WGC 帧回调可能并发，串行化 HDR 着色器初始化和同一 immediate context 上的预处理。
  std::mutex hdr_gpu_mutex;
  hdr_encoder::HdrShaderResources hdr_shaders;

  // 工作线程管理
  std::unique_ptr<std::jthread> worker_thread;
  std::condition_variable worker_cv;
  std::mutex worker_mutex;
  std::atomic<bool> should_stop{false};
  std::atomic<bool> cleanup_requested{false};

  // 请求队列
  std::queue<ScreenshotRequest> pending_requests;
  std::mutex request_mutex;

  // 活跃的捕获会话管理
  std::unordered_map<size_t, SessionInfo> active_sessions;
  std::atomic<size_t> next_session_id{1};

  // 清理定时器
  std::optional<utils::timeout::Timeout> cleanup_timer;
};

}  // namespace features::screenshot
