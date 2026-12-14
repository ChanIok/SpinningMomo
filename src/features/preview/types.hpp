#pragma once

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "features/composition_guides/rendering.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/graphics/d3d.hpp"
#include "utils/throttle/throttle.hpp"

namespace features::preview {

// 窗口类名
constexpr wchar_t PREVIEW_WINDOW_CLASS[] = L"SpinningMomoPreviewWindowClass";

// 内部消息常量
constexpr UINT WM_PREVIEW_CAPTURE_SIZE_CHANGED = WM_USER + 1;
constexpr UINT WM_PREVIEW_CAPTURE_FAILED = WM_USER + 2;

// 定时器 ID 常量
constexpr UINT_PTR TIMER_ID_TASKBAR_REDRAW = 1;
constexpr UINT_PTR TIMER_ID_PREVIEW_CLEANUP = 2;
constexpr UINT_PTR TIMER_ID_VIEWPORT_DRAG = 3;
constexpr UINT_PTR TIMER_ID_CAPTURE_RESIZE = 4;

// 定时延迟（毫秒）
constexpr UINT TASKBAR_REDRAW_DELAY_MS = 200;
constexpr UINT CAPTURE_RESIZE_DELAY_MS = 400;
constexpr UINT PREVIEW_CLEANUP_DELAY_MS = 3000;

// 视口框由 4 条边组成，每条边 2 个三角形（6 个顶点）
constexpr size_t VIEWPORT_VERTEX_COUNT = 24;

// 顶点结构体
struct Vertex {
  float x, y;
  float u, v;
};

// 视口框顶点结构体
struct ViewportVertex {
  struct Position {
    float x, y;
  } pos;
  struct Color {
    float r, g, b, a;
  } color;
};

// 视口状态（由 viewport_mutex 保护跨线程读写）
struct ViewportState {
  RECT viewport_rect{};
  RECT visible_game_area{};
  bool visible = true;
  bool game_window_fully_visible = false;
};

// 交互状态（仅 UI 线程访问）
struct InteractionState {
  bool is_dragging = false;
  bool viewport_dragging = false;
  POINT drag_start{};
  std::unique_ptr<utils::throttle::ThrottleState<float, float>> move_throttle;

  // 上次设置的游戏窗口位置（用于跳过重复的 SetWindowPos 调用）
  std::optional<POINT> last_game_window_pos;

  // 任务栏重绘状态
  bool taskbar_redraw_suppressed = false;
};

// DPI 相关尺寸（纯 POD，由 window 模块更新）
struct DpiDependentSizes {
  static constexpr int BASE_DRAG_BAR_HEIGHT = 24;  // 顶部隐形拖拽热区基准高度
  static constexpr int BASE_BORDER_WIDTH = 8;
  static constexpr int BASE_VIEWPORT_LINE_WIDTH = 3;  // 视口框线宽基准值 (3dp)

  UINT dpi = 96;
  int drag_bar_height = BASE_DRAG_BAR_HEIGHT;
  int border_width = BASE_BORDER_WIDTH;
  int viewport_line_width = BASE_VIEWPORT_LINE_WIDTH;
};

// 窗口尺寸状态（仅 UI 线程访问）
struct WindowSizeState {
  int window_width = 0;
  int window_height = 0;
  float aspect_ratio = 1.0f;
  int ideal_size = 0;
  int min_ideal_size = 0;
  int max_ideal_size = 0;
};

// 渲染相关资源（跨线程访问由 render_mutex 序列化）
struct RenderingResources {
  composition_guides::Layer guides;
  std::mutex render_mutex;
  std::atomic<bool> initialized = false;
  // WM_SIZE 同步重入启动流程时，将调整失败原因交回调用方（仅 UI 线程读写）。
  std::optional<std::string> resize_error;
  utils::graphics::d3d::D3DContext d3d_context;
  utils::graphics::d3d::ShaderResources basic_shaders;
  utils::graphics::d3d::ShaderResources viewport_shaders;
  wil::com_ptr<ID3D11Buffer> basic_vertex_buffer;
  wil::com_ptr<ID3D11Buffer> viewport_vertex_buffer;
  // 只缓存一个视图；通过其资源身份判断复用，不额外持有纹理指针。
  wil::com_ptr<ID3D11ShaderResourceView> capture_srv;
};

// 捕获会话（业务层封装）
struct CaptureState {
  utils::graphics::capture::CaptureSession session;
  std::atomic<bool> callback_active = false;
  std::atomic<std::uint64_t> last_reported_extent = 0;
  // 消息只携带编号，不携带可能已被销毁的会话指针。
  std::atomic<WPARAM> generation = 0;
  std::atomic<std::uint64_t> applied_extent = 0;
  int pending_width = 0;
  int pending_height = 0;
  std::chrono::steady_clock::time_point resize_due{};
};

}  // namespace features::preview
