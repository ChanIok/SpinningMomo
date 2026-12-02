#pragma once

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"

#include "utils/display/display.hpp"
#include "utils/graphics/capture.hpp"
#include "utils/graphics/d3d.hpp"

namespace features::overlay {

// 消息常量
constexpr UINT WM_GAME_WINDOW_FOREGROUND = WM_USER + 1;
constexpr UINT WM_WINDOW_EVENT = WM_USER + 2;
constexpr UINT WM_SCHEDULE_OVERLAY_CLEANUP = WM_USER + 3;
constexpr UINT WM_CANCEL_OVERLAY_CLEANUP = WM_USER + 4;
constexpr UINT WM_IMMEDIATE_OVERLAY_CLEANUP = WM_USER + 5;
constexpr UINT WM_TARGET_WINDOW_DESTROYED = WM_USER + 6;
constexpr UINT WM_APPLY_CAPTURE_SIZE = WM_USER + 7;
constexpr UINT WM_FLOATING_WINDOW_SHOWN = WM_USER + 8;

constexpr UINT_PTR OVERLAY_CLEANUP_TIMER_ID = 1;

enum class OverlayMode {
  MoveWindow,
  VirtualDisplay,
};

enum class VirtualCursorState {
  Inactive,
  InGameOnVirtual,
  OnViewingMonitor,
};

struct VirtualDisplayState {
  std::string device_path;
  utils::display::MonitorInfo monitor_info{};
  std::optional<utils::display::DisplayModeSnapshot> saved_mode;
  VirtualCursorState cursor_state = VirtualCursorState::Inactive;
  // 供渲染线程无锁判断是否应绘制自绘光标（仅 InGameOnVirtual 时为 true）。
  std::atomic<bool> draw_cursor = false;
  double last_relative_x = 0.5;
  double last_relative_y = 0.5;
  std::optional<int> saved_cursor_speed;
  int applied_cursor_speed = 0;
  SIZE last_cursor_speed_src_size{};
  SIZE last_cursor_speed_dest_size{};
  // 120Hz 轮询记录的上次光标观测态，仅在状态/位置变化时触发独立重绘。
  bool last_observed_cursor_visible = false;
  HCURSOR last_observed_cursor_handle = nullptr;
  POINT last_observed_cursor_pos{};
  // 当游戏窗口紧贴虚拟屏边界时，累计被动 WM_INPUT 向外推动量以判断是否跨边离开画面。
  int edge_push_left = 0;
  int edge_push_right = 0;
  int edge_push_top = 0;
  int edge_push_bottom = 0;
  // 记录我们主动施加到游戏客户区的 ClipCursor，避免每帧重复调用并确保退出时精确还原。
  std::optional<RECT> applied_clip_rect;
  RECT last_real_clip_rect{};
};

enum class CursorTextureType {
  Color,
  MaskedColor,
  Monochrome,
};

struct CursorTextureEntry {
  POINT hotspot{};
  SIZE size{};
  wil::com_ptr<ID3D11ShaderResourceView> srv;
  CursorTextureType type = CursorTextureType::Color;
};

struct CursorRenderState {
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

// 顶点结构体
struct Vertex {
  float x, y;
  float u, v;
};

// 窗口状态
struct WindowState {
  HWND overlay_hwnd = nullptr;
  HWND target_window = nullptr;
  HWND timer_window = nullptr;

  int screen_left = 0;
  int screen_top = 0;
  int screen_width = 0;
  int screen_height = 0;
  int window_width = 0;
  int window_height = 0;
  int cached_game_width = 0;
  int cached_game_height = 0;
  RECT game_window_rect{};

  bool use_letterbox_mode = false;

  bool overlay_window_shown = false;
};

// 渲染状态
struct RenderingState {
  utils::graphics::d3d::D3DContext d3d_context;
  utils::graphics::d3d::ShaderResources shader_resources;
  wil::com_ptr<ID3D11Texture2D> frame_texture;
  wil::com_ptr<ID3D11ShaderResourceView> capture_srv;
  ID3D11Texture2D* capture_srv_source = nullptr;
  // 虚拟屏模式下缓存已缩放到展示屏尺寸且不含光标的画面，供 120Hz 光标重绘与 XOR 底图读取。
  wil::com_ptr<ID3D11Texture2D> scene_texture;
  wil::com_ptr<ID3D11RenderTargetView> scene_rtv;
  wil::com_ptr<ID3D11ShaderResourceView> scene_srv;
  SIZE scene_size{};
  bool has_scene_frame = false;
  CursorRenderState cursor;
  std::mutex render_mutex;
  HANDLE frame_latency_object = nullptr;
  std::atomic<bool> resources_busy = false;  // 标记渲染资源是否正忙（如尺寸调整等）

  bool d3d_initialized = false;
  bool create_new_srv = true;
};

// 捕获状态
struct CaptureState {
  utils::graphics::capture::CaptureSession session;
  std::atomic<int> last_frame_width = 0;
  std::atomic<int> last_frame_height = 0;
};

// 交互状态
struct InteractionState {
  HWINEVENTHOOK foreground_event_hook = nullptr;
  HWINEVENTHOOK target_window_event_hook = nullptr;
  std::optional<POINT> last_game_window_pos;
  DWORD game_process_id = 0;
  bool is_game_focused = false;            // 前台窗口是否是游戏/overlay
  bool taskbar_redraw_suppressed = false;  // 任务栏重绘是否已禁用
};

// 线程状态
struct ThreadState {
  std::jthread hook_thread;
  std::jthread window_manager_thread;

  DWORD hook_thread_id = 0;
  DWORD window_manager_thread_id = 0;
};

}  // namespace features::overlay
