#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "features/preview/types.hpp"

namespace features::preview {

// 预览窗口完整状态（纯 POD）
struct PreviewState {
  // 跨会话复用的窗口与图形宿主资源
  HWND hwnd = nullptr;
  bool is_first_show = true;
  WindowSizeState size;
  DpiDependentSizes dpi_sizes;
  RenderingResources rendering_resources;
  CaptureState capture_state;

  // 单次运行会话态
  std::atomic<bool> running = false;
  bool enable_hdr = false;
  HWND target_window = nullptr;
  InteractionState interaction;

  // 视口与屏幕几何（UI 线程与 WGC 回调线程共享，由 viewport_mutex 保护）
  std::mutex viewport_mutex;
  ViewportState viewport;
  RECT game_window_rect{};
  RECT screen_rect{};
  bool has_screen_rect = false;
};

}  // namespace features::preview
