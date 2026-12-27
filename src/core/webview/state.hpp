#pragma once

#include "vendor/std.hpp"

#include "vendor/webview2.hpp"
#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"
#include "vendor/windows/dcomp.hpp"

#include "core/webview/types.hpp"

namespace core::webview {

constexpr UINT kWM_APP_BEGIN_RESIZE = WM_APP + 2;
// WM_APP + 3：通知 WebView 窗口线程对虚拟主机映射进行协调同步
// 由 register/unregister_virtual_host_folder_mapping 触发，实际执行在窗口消息循环中
constexpr UINT kWM_APP_RECONCILE_VIRTUAL_HOST_MAPPINGS = WM_APP + 3;
// WM_APP + 4：延迟重建 WebView 宿主，确保当前事件批次中的 RPC 响应先完成投递
constexpr UINT kWM_APP_RECREATE_WEBVIEW_HOST = WM_APP + 4;

// Composition Hosting 运行时资源
struct HostRuntime {
  wil::com_ptr<ID3D11Device> d3d_device;
  wil::com_ptr<IDCompositionDevice> dcomp_device;
  wil::com_ptr<IDCompositionTarget> dcomp_target;
  wil::com_ptr<IDCompositionVisual> dcomp_root_visual;
};

// WebView窗口状态
struct WindowState {
  HWND webview_hwnd = nullptr;
  int width = 1080;
  int height = 720;
  int x = 0;
  int y = 0;
  std::optional<SIZE> temporary_size;
  bool is_visible = false;
  bool is_maximized = false;
  bool is_fullscreen = false;
  bool has_fullscreen_restore_state = false;
  DWORD fullscreen_restore_style = 0;
  WINDOWPLACEMENT fullscreen_restore_placement{sizeof(WINDOWPLACEMENT)};
  HMONITOR current_monitor = nullptr;
  bool has_display_hdr_snapshot = false;
  bool display_hdr_active = false;
  float display_max_luminance_nits = 1000.0f;
  float display_sdr_white_level_nits = 203.0f;
  float display_hdr_headroom = 1.0f;
};

// WebView核心资源
enum class VirtualHostResourceAccessKind {
  deny = COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY,
  allow = COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW,
  deny_cors = COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS,
};

struct VirtualHostFolderMapping {
  std::wstring folder_path;
  VirtualHostResourceAccessKind access_kind = VirtualHostResourceAccessKind::deny_cors;
};

struct DocumentCreatedScript {
  std::string id;
  std::wstring script;
};

struct CoreResources {
  wil::com_ptr<ICoreWebView2Environment> environment;
  wil::com_ptr<ICoreWebView2Controller> controller;
  wil::com_ptr<ICoreWebView2CompositionController> composition_controller;
  wil::com_ptr<ICoreWebView2CompositionController4> composition_controller4;
  wil::com_ptr<ICoreWebView2> webview;

  // 事件注册令牌，用于清理时取消注册
  EventRegistrationToken navigation_starting_token{};
  EventRegistrationToken navigation_completed_token{};
  EventRegistrationToken new_window_requested_token{};
  EventRegistrationToken web_message_received_token{};
  EventRegistrationToken cursor_changed_token{};
  std::vector<EventRegistrationToken> webresource_requested_tokens;

  // Composition Hosting 下由 WebView2 计算、宿主窗口实际应用的光标。
  HCURSOR composition_cursor = nullptr;

  std::wstring user_data_folder;
  std::wstring current_url;

  // WebView 资源解析器注册表
  std::unique_ptr<WebResolverRegistry> web_resolvers;
  std::unordered_map<std::wstring, VirtualHostFolderMapping> virtual_host_folder_mappings;
  // 已成功应用到 WebView2 的映射快照（host -> mapping）
  // reconcile 时和 virtual_host_folder_mappings（期望状态）做双向差异计算。
  std::unordered_map<std::wstring, VirtualHostFolderMapping> applied_virtual_host_folder_mappings;
  std::mutex virtual_host_folder_mappings_mutex;
  std::unordered_map<std::string, DocumentCreatedScript> document_created_scripts;
  std::mutex document_created_scripts_mutex;
  HostRuntime host_runtime;

  // 构造函数：初始化解析器注册表
  CoreResources() : web_resolvers(std::make_unique<WebResolverRegistry>()) {}
};

// 消息通信状态
struct MessageState {
  std::queue<std::string> pending_messages;
  std::unordered_map<std::string, std::string> message_responses;
  std::unordered_map<std::string, std::move_only_function<void(const std::string&) const>> handlers;
  std::mutex message_mutex;
  std::atomic<uint64_t> next_message_id{0};
};

// WebView配置
struct WebViewConfig {
  std::wstring user_data_folder = L"webview2";
  std::wstring initial_url = L"";  // 运行时根据编译模式自动设置
  std::vector<std::wstring> allowed_origins;
  bool enable_password_autosave = false;
  bool enable_general_autofill = false;

  // 前端加载配置
  std::wstring frontend_dist_path = L"./resources/web";    // 前端构建产物路径
  std::wstring virtual_host_name = L"app.test";            // 前端虚拟主机名
  std::wstring static_host_name = L"static.test";          // 通用静态资源路径
  std::wstring background_host_name = L"background.test";  // 托管背景虚拟主机名
  std::wstring thumbnail_host_name = L"thumbs.test";       // 缩略图虚拟主机名
  std::wstring dev_server_url = L"http://localhost:5173";  // 开发服务器URL
};

struct DiskCacheClearState {
  std::uint64_t request_id = 0;
  std::function<void(std::expected<void, std::string>)> completion;
};

// WebView完整状态
struct WebViewState {
  WindowState window;
  CoreResources resources;
  MessageState messaging;
  WebViewConfig config;
  std::wstring pending_initial_url;
  std::move_only_function<void()> reveal_after_initial_navigation;
  // 仅由 UI 线程读写；请求编号用于忽略关闭或重建视图后的迟到回调。
  DiskCacheClearState cache_clear;

  bool is_initialized = false;
  bool is_ready = false;
  bool has_initial_content = false;
};

}  // namespace core::webview
