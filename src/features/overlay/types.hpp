#pragma once

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "features/composition_guides/rendering.hpp"
#include "utils/display/display.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/graphics/d3d.hpp"

namespace features::overlay {

// overlay_hwnd（主线程）控制面消息
constexpr UINT WM_GAME_WINDOW_FOREGROUND = WM_USER + 1;
constexpr UINT WM_SCHEDULE_OVERLAY_CLEANUP = WM_USER + 2;
constexpr UINT WM_CANCEL_OVERLAY_CLEANUP = WM_USER + 3;
constexpr UINT WM_IMMEDIATE_OVERLAY_CLEANUP = WM_USER + 4;
constexpr UINT WM_TARGET_WINDOW_DESTROYED = WM_USER + 5;
constexpr UINT WM_APPLY_CAPTURE_SIZE = WM_USER + 6;
constexpr UINT WM_REFRESH_LAYOUT = WM_USER + 7;

// worker_hwnd（交互工作线程）事件消息
constexpr UINT WM_WORKER_FOREGROUND_EVENT = WM_USER + 10;
constexpr UINT WM_WORKER_FLOATING_WINDOW_SHOWN = WM_USER + 11;

constexpr UINT_PTR OVERLAY_CLEANUP_TIMER_ID = 1;
constexpr UINT_PTR WORKER_TICK_TIMER_ID = 1;

enum class OverlayMode {
  MoveWindow,
  VirtualDisplay,
};

enum class VirtualCursorState {
  Inactive,
  InGameOnVirtual,
  OnViewingMonitor,
};

enum class CursorTextureType {
  Color,
  MaskedColor,
  Monochrome,
};

struct Vertex {
  float x, y;
  float u, v;
};

struct CursorTextureEntry {
  POINT hotspot{};
  SIZE size{};
  wil::com_ptr<ID3D11ShaderResourceView> srv;
  CursorTextureType type = CursorTextureType::Color;
};

struct CursorRendererState {
  std::unordered_map<HCURSOR, CursorTextureEntry> cache;
  wil::com_ptr<ID3D11Buffer> vertex_buffer;
  wil::com_ptr<ID3D11Buffer> constant_buffer;
  wil::com_ptr<ID3D11SamplerState> point_sampler;
  wil::com_ptr<ID3D11PixelShader> color_ps;
  wil::com_ptr<ID3D11PixelShader> masked_ps;
  wil::com_ptr<ID3D11PixelShader> monochrome_ps;
  float sdr_white_scale = 1.0f;
  bool initialized = false;
};

// 宿主层状态：跨会话复用，停机 3 秒后延迟释放 D3D 与 WGC 资源
struct HostState {
  composition_guides::Layer guides;
  HWND overlay_hwnd = nullptr;

  utils::graphics::d3d::D3DContext d3d_context;
  utils::graphics::d3d::ShaderResources shader_resources;
  wil::com_ptr<ID3D11ShaderResourceView> capture_srv;
  ID3D11Texture2D* capture_srv_source = nullptr;

  // VirtualDisplay 模式下缓存缩放到展示屏尺寸且不含光标的画面，供 120Hz 光标重绘与 XOR 底图读取
  wil::com_ptr<ID3D11Texture2D> scene_texture;
  wil::com_ptr<ID3D11RenderTargetView> scene_rtv;
  wil::com_ptr<ID3D11ShaderResourceView> scene_srv;
  SIZE scene_size{};
  bool has_scene_frame = false;

  CursorRendererState cursor_renderer;
  utils::graphics::capture::CaptureSession capture_session;

  std::mutex render_mutex;
  std::atomic<bool> resources_busy = false;
  bool d3d_initialized = false;
  bool enable_hdr = false;
  bool create_new_srv = true;
};

// 展示屏尺寸与当前 overlay 布局（纯 POD，会话结束一键清零）
struct ViewingMetrics {
  int screen_left = 0;
  int screen_top = 0;
  int screen_width = 0;
  int screen_height = 0;
  int window_width = 0;
  int window_height = 0;
  int cached_game_width = 0;
  int cached_game_height = 0;
  bool overlay_window_shown = false;
};

// 单一后台交互工作线程状态
struct WorkerState {
  std::jthread thread;
  std::atomic<DWORD> thread_id = 0;
  std::atomic<HWND> message_hwnd = nullptr;
  HWINEVENTHOOK foreground_hook = nullptr;
  HWINEVENTHOOK target_destroy_hook = nullptr;
  DWORD game_process_id = 0;
  bool is_game_focused = false;
};

// MoveWindow 模式会话运行态（纯 POD，会话结束一键清零）
struct MoveWindowSession {
  std::optional<POINT> last_game_window_pos;
  bool taskbar_redraw_suppressed = false;
};

// VirtualDisplay 模式光标路由运行态（纯 POD，会话结束一键清零）
struct VirtualDisplaySession {
  VirtualCursorState cursor_state = VirtualCursorState::Inactive;
  double last_relative_x = 0.5;
  double last_relative_y = 0.5;
  std::optional<int> saved_cursor_speed;
  int applied_cursor_speed = 0;
  SIZE last_cursor_speed_src_size{};
  SIZE last_cursor_speed_dest_size{};
  // 120Hz 轮询记录的上次光标观测态，仅在状态/位置变化时触发独立重绘
  bool last_observed_cursor_visible = false;
  HCURSOR last_observed_cursor_handle = nullptr;
  POINT last_observed_cursor_pos{};
  // 当游戏窗口紧贴虚拟屏边界时，累计被动 WM_INPUT 向外推动量以判断是否跨边离开画面
  int edge_push_left = 0;
  int edge_push_right = 0;
  int edge_push_top = 0;
  int edge_push_bottom = 0;
  // 记录主动施加到游戏客户区的 ClipCursor，避免每帧重复调用并确保退出时精确还原
  std::optional<RECT> applied_clip_rect;
  RECT last_real_clip_rect{};
};

// 单次运行会话状态：start_overlay 初始化，stop_overlay 统一清零
struct SessionState {
  OverlayMode mode = OverlayMode::MoveWindow;
  HWND target_window = nullptr;
  ViewingMetrics layout;

  std::atomic<int> last_frame_width = 0;
  std::atomic<int> last_frame_height = 0;

  WorkerState worker;
  MoveWindowSession move_window;
  VirtualDisplaySession virtual_display;

  // 供渲染线程无锁判断是否叠加自绘光标（仅 VirtualDisplay 且 InGameOnVirtual 时为 true）
  std::atomic<bool> draw_virtual_cursor = false;

  std::atomic<bool> running = false;
  std::atomic<bool> is_transforming = false;
  std::atomic<bool> freeze_rendering = false;
  std::atomic<bool> freeze_after_first_frame = false;
};

// 虚拟屏环境快照：生命周期略长于单次 Session（缩小退出时需等游戏窗迁回物理屏后再恢复分辨率）
struct VirtualDisplayEnv {
  std::string device_path;
  utils::display::MonitorInfo monitor_info{};
  std::optional<utils::display::DisplayModeSnapshot> saved_mode;
};

}  // namespace features::overlay
