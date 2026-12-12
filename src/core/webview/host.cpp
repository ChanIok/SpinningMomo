#include "core/webview/host.hpp"

#include "vendor/std.hpp"

#include "vendor/rfl.hpp"
#include "vendor/webview2.hpp"
#include "vendor/wil.hpp"
#include "vendor/windows.hpp"
#include "vendor/windows/d3d11.hpp"
#include "vendor/windows/dcomp.hpp"
#include "vendor/windows/dxgi.hpp"
#include "vendor/windows/shellapi.hpp"
#include "vendor/windows/wrl.hpp"

#include "core/build_config.hpp"
#include "core/rpc/types.hpp"
#include "core/state/app_state.hpp"
#include "core/webview/rpc_bridge.hpp"
#include "core/webview/state.hpp"
#include "core/webview/static.hpp"
#include "features/settings/state.hpp"
#include "utils/logger/logger.hpp"
#include "utils/path/path.hpp"
#include "utils/string/string.hpp"

namespace core::webview::host::detail {

struct DirectWindowBridgeMessage {
  std::string type;
  std::optional<std::string> edge;
};

struct ImportDroppedFilesBridgeParams {
  std::int64_t folder_id = 0;
};

struct ImportDroppedFilesRpcParams {
  std::int64_t folder_id = 0;
  std::vector<std::string> source_paths;
};

auto clear_host_runtime(core::webview::HostRuntime& host_runtime) -> void {
  host_runtime.dcomp_root_visual.reset();
  host_runtime.dcomp_target.reset();
  host_runtime.dcomp_device.reset();
  host_runtime.d3d_device.reset();
}

auto resize_edge_to_wmsz(std::string_view edge) -> std::optional<WPARAM> {
  if (edge == "left") {
    return WMSZ_LEFT;
  }
  if (edge == "right") {
    return WMSZ_RIGHT;
  }
  if (edge == "top") {
    return WMSZ_TOP;
  }
  if (edge == "topLeft") {
    return WMSZ_TOPLEFT;
  }
  if (edge == "topRight") {
    return WMSZ_TOPRIGHT;
  }
  if (edge == "bottom") {
    return WMSZ_BOTTOM;
  }
  if (edge == "bottomLeft") {
    return WMSZ_BOTTOMLEFT;
  }
  if (edge == "bottomRight") {
    return WMSZ_BOTTOMRIGHT;
  }
  return std::nullopt;
}

auto try_handle_direct_window_bridge_message(core::AppState& state, const std::string& message)
    -> bool {
  auto bridge_message_result = rfl::json::read<DirectWindowBridgeMessage>(message);
  if (!bridge_message_result) {
    return false;
  }

  const auto& bridge_message = bridge_message_result.value();
  if (bridge_message.type != "window.beginResize") {
    return false;
  }

  auto hwnd = state.webview ? state.webview->window.webview_hwnd : nullptr;
  if (!hwnd) {
    Logger().warn("Ignored window.beginResize bridge message: WebView window not created");
    return true;
  }

  if (!bridge_message.edge) {
    Logger().warn("Ignored window.beginResize bridge message: missing edge");
    return true;
  }

  auto resize_edge = resize_edge_to_wmsz(*bridge_message.edge);
  if (!resize_edge) {
    Logger().warn("Ignored window.beginResize bridge message: unsupported edge {}",
                  *bridge_message.edge);
    return true;
  }

  if (state.webview->window.is_fullscreen || IsZoomed(hwnd) == TRUE) {
    return true;
  }

  if (!PostMessageW(hwnd, core::webview::kWM_APP_BEGIN_RESIZE, *resize_edge, 0)) {
    Logger().warn("Failed to post deferred resize message for edge: {}", *bridge_message.edge);
    return true;
  }

  Logger().debug("WebView window deferred resize request from edge: {}", *bridge_message.edge);
  return true;
}

// DOM File 的绝对路径只在原生侧可见；重建参数可避免接受前端伪造的 sourcePaths。
auto attach_dropped_file_paths(ICoreWebView2WebMessageReceivedEventArgs* args,
                               const std::string& message) -> std::optional<std::string> {
  // 只拦截拖拽导入方法，其他 WebView 消息保持原始 RPC 处理路径。
  auto request_result =
      rfl::json::read<core::rpc::JsonRpcRequest, rfl::SnakeCaseToCamelCase>(message);
  if (!request_result || request_result->method != "gallery.importDroppedFilesToFolder") {
    return std::nullopt;
  }

  // JSON 只提供目标文件夹，源路径必须由 AdditionalObjects 中的 File 生成。
  auto request = std::move(request_result.value());
  auto bridge_params_result =
      rfl::from_generic<ImportDroppedFilesBridgeParams, rfl::SnakeCaseToCamelCase,
                        rfl::DefaultIfMissing>(request.params.value_or(rfl::Generic::Object()));
  if (!bridge_params_result) {
    Logger().warn("Dropped file import request has invalid parameters: {}",
                  bridge_params_result.error().what());
    return std::nullopt;
  }

  ImportDroppedFilesRpcParams params{
      .folder_id = bridge_params_result->folder_id,
  };

  // WebView2 把每个 DOM File 投影为 ICoreWebView2File，原生侧才能读取绝对路径。
  auto args2 = wil::com_ptr<ICoreWebView2WebMessageReceivedEventArgs>(args)
                   .try_query<ICoreWebView2WebMessageReceivedEventArgs2>();
  if (!args2) {
    Logger().warn("WebView2 AdditionalObjects interface is unavailable for dropped file import");
  } else {
    wil::com_ptr<ICoreWebView2ObjectCollectionView> objects;
    HRESULT hr = args2->get_AdditionalObjects(objects.put());
    if (SUCCEEDED(hr) && objects) {
      UINT count = 0;
      if (SUCCEEDED(objects->get_Count(&count))) {
        params.source_paths.reserve(count);
        for (UINT index = 0; index < count; ++index) {
          // 非 File 附加对象与空路径不进入业务参数。
          wil::com_ptr<IUnknown> object;
          if (FAILED(objects->GetValueAtIndex(index, object.put())) || !object) {
            continue;
          }
          auto file = object.try_query<ICoreWebView2File>();
          if (!file) {
            continue;
          }
          wil::unique_cotaskmem_string path;
          if (SUCCEEDED(file->get_Path(path.put())) && path && path.get()[0] != L'\0') {
            params.source_paths.push_back(utils::string::ToUtf8(path.get()));
          }
        }
      }
    } else {
      Logger().warn("Failed to read dropped file AdditionalObjects: {}", hr);
    }
  }

  // 用宿主解析出的路径覆盖请求参数，再交还统一 JSON-RPC 管线。
  request.params = rfl::to_generic<rfl::SnakeCaseToCamelCase>(params);
  return rfl::json::write<rfl::SnakeCaseToCamelCase>(request);
}

auto create_composition_host(HWND hwnd, core::webview::HostRuntime& host_runtime)
    -> std::expected<void, std::string> {
  clear_host_runtime(host_runtime);

  UINT d3d_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
  d3d_flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  wil::com_ptr<ID3D11DeviceContext> d3d_context;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, d3d_flags, nullptr, 0,
                                 D3D11_SDK_VERSION, host_runtime.d3d_device.put(), nullptr,
                                 d3d_context.put());
  if (FAILED(hr)) {
    return std::unexpected(
        std::format("Failed to create D3D11 device for WebView composition: 0x{:08X}",
                    static_cast<unsigned>(hr)));
  }

  wil::com_ptr<IDXGIDevice> dxgi_device;
  hr = host_runtime.d3d_device->QueryInterface(IID_PPV_ARGS(&dxgi_device));
  if (FAILED(hr)) {
    return std::unexpected(
        std::format("Failed to query IDXGIDevice for WebView composition: 0x{:08X}",
                    static_cast<unsigned>(hr)));
  }

  hr = DCompositionCreateDevice(dxgi_device.get(), IID_PPV_ARGS(&host_runtime.dcomp_device));
  if (FAILED(hr)) {
    return std::unexpected(
        std::format("Failed to create DComposition device: 0x{:08X}", static_cast<unsigned>(hr)));
  }

  hr = host_runtime.dcomp_device->CreateTargetForHwnd(hwnd, TRUE, host_runtime.dcomp_target.put());
  if (FAILED(hr)) {
    return std::unexpected(
        std::format("Failed to create DComposition target for WebView window: 0x{:08X}",
                    static_cast<unsigned>(hr)));
  }

  hr = host_runtime.dcomp_device->CreateVisual(host_runtime.dcomp_root_visual.put());
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to create DComposition root visual: 0x{:08X}",
                                       static_cast<unsigned>(hr)));
  }

  hr = host_runtime.dcomp_target->SetRoot(host_runtime.dcomp_root_visual.get());
  if (FAILED(hr)) {
    return std::unexpected(
        std::format("Failed to set DComposition root visual: 0x{:08X}", static_cast<unsigned>(hr)));
  }

  hr = host_runtime.dcomp_device->Commit();
  if (FAILED(hr)) {
    return std::unexpected(std::format("Failed to commit initial DComposition tree: 0x{:08X}",
                                       static_cast<unsigned>(hr)));
  }

  return {};
}

auto is_system_light_theme() -> bool {
  DWORD value = 0;
  DWORD value_size = sizeof(value);
  auto status = RegGetValueW(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &value_size);

  if (status != ERROR_SUCCESS) {
    Logger().warn("Failed to read system theme from registry, fallback to dark mode");
    return false;
  }

  return value != 0;
}

auto resolve_opaque_background_color(std::string_view theme_mode) -> COREWEBVIEW2_COLOR {
  // Match web/src/index.css surface-bottom colors for light/dark themes.
  // COREWEBVIEW2_COLOR field order is A, R, G, B.
  constexpr COREWEBVIEW2_COLOR light_color{255, 239, 239, 239};  // #efefef
  constexpr COREWEBVIEW2_COLOR dark_color{255, 25, 25, 25};      // #191919

  if (theme_mode == "light") return light_color;
  if (theme_mode == "dark") return dark_color;

  return is_system_light_theme() ? light_color : dark_color;
}

auto read_background_mode(core::AppState& state) -> std::pair<bool, std::string> {
  bool transparent_enabled = false;
  std::string theme_mode = "system";
  if (state.settings) {
    transparent_enabled = state.settings->raw.ui.webview_window.enable_transparent_background;
    theme_mode = state.settings->raw.ui.web_theme.mode;
  }
  return {transparent_enabled, std::move(theme_mode)};
}

auto use_composition_host_from_settings(core::AppState& state) -> bool {
  if (!state.settings) {
    return false;
  }
  return state.settings->raw.ui.webview_window.enable_transparent_background;
}

auto apply_default_background(ICoreWebView2Controller* controller, bool transparent_enabled,
                              std::string_view theme_mode) -> void {
  wil::com_ptr<ICoreWebView2Controller2> controller2;
  if (FAILED(controller->QueryInterface(IID_PPV_ARGS(&controller2))) || !controller2) {
    Logger().warn("ICoreWebView2Controller2 unavailable, WebView background not applied");
    return;
  }

  auto color = transparent_enabled ? COREWEBVIEW2_COLOR{0, 0, 0, 0}
                                   : resolve_opaque_background_color(theme_mode);
  auto hr = controller2->put_DefaultBackgroundColor(color);
  if (FAILED(hr)) {
    Logger().warn("Failed to apply WebView default background color: {}", hr);
    return;
  }

  Logger().info("WebView2 default background updated: transparent={}, alpha={}",
                transparent_enabled ? "true" : "false", static_cast<int>(color.A));
}

auto is_http_or_https_uri(std::wstring_view uri) -> bool {
  auto starts_with_icase = [](std::wstring_view hay, std::wstring_view needle) -> bool {
    if (hay.size() < needle.size()) {
      return false;
    }
    for (size_t i = 0; i < needle.size(); ++i) {
      wchar_t a = hay[i];
      wchar_t b = needle[i];
      if (a >= L'A' && a <= L'Z') {
        a = static_cast<wchar_t>(a - L'A' + L'a');
      }
      if (b >= L'A' && b <= L'Z') {
        b = static_cast<wchar_t>(b - L'A' + L'a');
      }
      if (a != b) {
        return false;
      }
    }
    return true;
  };
  return starts_with_icase(uri, L"https://") || starts_with_icase(uri, L"http://");
}

class NavigationStartingEventHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2NavigationStartingEventHandler> {
 private:
  core::AppState* m_state;

 public:
  explicit NavigationStartingEventHandler(core::AppState* state) : m_state(state) {}

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2NavigationStartingEventArgs* args) {
    (void)sender;
    (void)args;
    if (m_state) {
      Logger().debug("WebView navigation starting");
    }
    return S_OK;
  }
};

class NavigationCompletedEventHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2NavigationCompletedEventHandler> {
 private:
  core::AppState* m_state;

 public:
  explicit NavigationCompletedEventHandler(core::AppState* state) : m_state(state) {}

  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender,
                                   ICoreWebView2NavigationCompletedEventArgs* args) {
    (void)sender;
    if (!m_state) return S_OK;

    BOOL success;
    args->get_IsSuccess(&success);

    if (success) {
      auto& webview_state = *m_state->webview;
      if (!webview_state.has_initial_content) {
        webview_state.has_initial_content = true;
        if (auto hwnd = webview_state.window.webview_hwnd; hwnd) {
          InvalidateRect(hwnd, nullptr, TRUE);
        }
      }
      Logger().info("WebView navigation completed successfully");
    } else {
      COREWEBVIEW2_WEB_ERROR_STATUS error;
      args->get_WebErrorStatus(&error);
      Logger().error("WebView navigation failed with error: {}", static_cast<int>(error));
    }

    return S_OK;
  }
};

auto setup_navigation_events(core::AppState* state, ICoreWebView2* webview,
                             core::webview::CoreResources& resources) -> HRESULT {
  if (!state || !webview) return E_FAIL;

  auto navigation_starting_handler = Microsoft::WRL::Make<NavigationStartingEventHandler>(state);
  HRESULT hr = webview->add_NavigationStarting(navigation_starting_handler.Get(),
                                               &resources.navigation_starting_token);
  if (FAILED(hr)) {
    Logger().error("Failed to register NavigationStarting event: {}", hr);
    return hr;
  }

  auto navigation_completed_handler = Microsoft::WRL::Make<NavigationCompletedEventHandler>(state);
  hr = webview->add_NavigationCompleted(navigation_completed_handler.Get(),
                                        &resources.navigation_completed_token);
  if (FAILED(hr)) {
    Logger().error("Failed to register NavigationCompleted event: {}", hr);
    return hr;
  }

  Logger().debug("Navigation events registered successfully");
  return S_OK;
}

auto setup_new_window_requested(core::AppState* state, ICoreWebView2* webview,
                                core::webview::CoreResources& resources) -> HRESULT {
  if (!state || !webview) return E_FAIL;
  (void)state;

  auto handler = Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
      [](ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
        (void)sender;

        BOOL user_initiated = FALSE;
        if (FAILED(args->get_IsUserInitiated(&user_initiated))) {
          args->put_Handled(TRUE);
          return S_OK;
        }
        if (!user_initiated) {
          args->put_Handled(TRUE);
          return S_OK;
        }

        wil::unique_cotaskmem_string uri_raw;
        if (FAILED(args->get_Uri(&uri_raw)) || !uri_raw) {
          args->put_Handled(TRUE);
          return S_OK;
        }

        if (!is_http_or_https_uri(uri_raw.get())) {
          Logger().warn("NewWindowRequested ignored non-http(s) URI: {}",
                        utils::string::ToUtf8(uri_raw.get()));
          args->put_Handled(TRUE);
          return S_OK;
        }

        SHELLEXECUTEINFOW exec_info{
            .cbSize = sizeof(exec_info),
            .fMask = SEE_MASK_NOASYNC,
            .lpVerb = L"open",
            .lpFile = uri_raw.get(),
            .nShow = SW_SHOWNORMAL,
        };
        if (!ShellExecuteExW(&exec_info)) {
          Logger().warn("ShellExecuteExW failed for NewWindowRequested URI: {}",
                        utils::string::ToUtf8(uri_raw.get()));
        }
        args->put_Handled(TRUE);
        return S_OK;
      });

  HRESULT hr =
      webview->add_NewWindowRequested(handler.Get(), &resources.new_window_requested_token);
  if (FAILED(hr)) {
    Logger().error("Failed to register NewWindowRequested event: {}", hr);
    return hr;
  }

  Logger().debug("NewWindowRequested handler registered successfully");
  return S_OK;
}

auto setup_message_handler(core::AppState* state, ICoreWebView2* webview,
                           core::webview::CoreResources& resources) -> HRESULT {
  if (!state || !webview) return E_FAIL;

  auto message_handler = core::webview::rpc_bridge::create_message_handler(*state);

  auto webview_message_handler =
      Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [state, message_handler](ICoreWebView2* sender,
                                   ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
            (void)sender;
            try {
              LPWSTR message_raw;
              HRESULT hr = args->get_WebMessageAsJson(&message_raw);

              if (SUCCEEDED(hr) && message_raw) {
                std::string message = utils::string::ToUtf8(message_raw);
                if (!detail::try_handle_direct_window_bridge_message(*state, message)) {
                  auto enriched_message = detail::attach_dropped_file_paths(args, message);
                  message_handler(enriched_message.value_or(std::move(message)));
                }
                CoTaskMemFree(message_raw);
              }

              return S_OK;
            } catch (const std::exception& e) {
              Logger().error("Error in WebView message handler: {}", e.what());
              return E_FAIL;
            }
          });

  HRESULT hr = webview->add_WebMessageReceived(webview_message_handler.Get(),
                                               &resources.web_message_received_token);
  if (FAILED(hr)) {
    Logger().error("Failed to register WebMessageReceived handler: {}", hr);
    return hr;
  }

  Logger().debug("Message handler registered successfully");
  return S_OK;
}

auto setup_virtual_host_mapping(ICoreWebView2* webview, core::webview::WebViewConfig& config)
    -> HRESULT {
  if (!webview) return E_FAIL;

  auto dist_path_result = utils::path::GetEmbeddedWebRootDirectory();
  if (!dist_path_result) {
    Logger().error("Failed to resolve embedded web root: {}", dist_path_result.error());
    return E_FAIL;
  }

  auto dist_path = dist_path_result.value().wstring();

  wil::com_ptr<ICoreWebView2_3> webview3;
  HRESULT hr = webview->QueryInterface(IID_PPV_ARGS(&webview3));
  if (FAILED(hr)) {
    Logger().error("Failed to query ICoreWebView2_3 interface: {}", hr);
    return hr;
  }

  if (!webview3) {
    Logger().error("ICoreWebView2_3 interface not available");
    return E_NOINTERFACE;
  }

  hr = webview3->SetVirtualHostNameToFolderMapping(
      config.virtual_host_name.c_str(), dist_path.c_str(),
      COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
  if (FAILED(hr)) {
    Logger().error("Failed to set virtual host mapping: {}", hr);
    return hr;
  }

  Logger().info("Virtual host mapping established: {} -> {}",
                utils::string::ToUtf8(config.virtual_host_name), utils::string::ToUtf8(dist_path));
  return S_OK;
}

auto apply_registered_virtual_host_folder_mappings(core::AppState& state, ICoreWebView2* webview)
    -> HRESULT {
  // 每个新实例都要在首次导航前应用固定资源映射和已登记的动态映射。
  if (!webview) return E_FAIL;

  wil::com_ptr<ICoreWebView2_3> webview3;
  auto hr = webview->QueryInterface(IID_PPV_ARGS(&webview3));
  if (FAILED(hr)) {
    Logger().warn("Failed to query ICoreWebView2_3 for registered virtual host mappings: {}", hr);
    return hr;
  }
  if (!webview3) {
    Logger().warn("ICoreWebView2_3 interface not available for registered virtual host mappings");
    return E_NOINTERFACE;
  }

  std::vector<std::pair<std::wstring, core::webview::VirtualHostFolderMapping>> mappings;
  {
    std::lock_guard<std::mutex> lock(state.webview->resources.virtual_host_folder_mappings_mutex);
    for (const auto& [host_name, mapping] : state.webview->resources.virtual_host_folder_mappings) {
      mappings.emplace_back(host_name, mapping);
    }
    state.webview->resources.applied_virtual_host_folder_mappings.clear();
  }

  // 单个目录失败不应阻断其他映射，但不能把部分成功报告为全部就绪。
  HRESULT first_failure = S_OK;
  for (const auto& [host_name, mapping] : mappings) {
    hr = webview3->SetVirtualHostNameToFolderMapping(
        host_name.c_str(), mapping.folder_path.c_str(),
        static_cast<COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND>(mapping.access_kind));
    if (FAILED(hr)) {
      if (SUCCEEDED(first_failure)) first_failure = hr;
      Logger().error("Failed to restore virtual host mapping {} -> {}: {}",
                     utils::string::ToUtf8(host_name), utils::string::ToUtf8(mapping.folder_path),
                     hr);
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(state.webview->resources.virtual_host_folder_mappings_mutex);
      state.webview->resources.applied_virtual_host_folder_mappings[host_name] = mapping;
    }

    Logger().info("Restored virtual host mapping: {} -> {}", utils::string::ToUtf8(host_name),
                  utils::string::ToUtf8(mapping.folder_path));
  }

  return first_failure;
}

auto apply_registered_document_created_scripts(core::AppState& state, ICoreWebView2* webview)
    -> HRESULT {
  if (!webview || !state.webview) {
    return E_FAIL;
  }

  std::vector<core::webview::DocumentCreatedScript> scripts;
  {
    std::lock_guard<std::mutex> lock(state.webview->resources.document_created_scripts_mutex);
    scripts.reserve(state.webview->resources.document_created_scripts.size());
    for (const auto& [id, script] : state.webview->resources.document_created_scripts) {
      (void)id;
      scripts.push_back(script);
    }
  }

  for (const auto& script : scripts) {
    HRESULT hr = webview->AddScriptToExecuteOnDocumentCreated(script.script.c_str(), nullptr);
    if (FAILED(hr)) {
      Logger().warn("Failed to register document-created script {}: {}", script.id, hr);
      return hr;
    }
  }

  if (!scripts.empty()) {
    Logger().info("Registered {} WebView document-created script(s)", scripts.size());
  }

  return S_OK;
}

auto select_initial_url(core::webview::WebViewState& webview_state) -> void {
  auto& config = webview_state.config;
  if (!webview_state.pending_initial_url.empty()) {
    config.initial_url = std::move(webview_state.pending_initial_url);
    webview_state.pending_initial_url.clear();
    Logger().info("Using pending WebView initial URL: {}",
                  utils::string::ToUtf8(config.initial_url));
    return;
  }

  if (core::build_config::is_debug_build()) {
    config.initial_url = config.dev_server_url;
    Logger().info("Debug mode: Using Vite dev server at {}",
                  utils::string::ToUtf8(config.dev_server_url));
  } else {
    config.initial_url = L"https://" + config.virtual_host_name + L"/index.html";
    Logger().info("Release mode: Using built frontend from resources/web");
  }
}

auto enable_non_client_region_support(ICoreWebView2* webview) -> bool {
  if (!webview) return false;

  wil::com_ptr<ICoreWebView2Settings> settings;
  auto hr = webview->get_Settings(settings.put());
  if (FAILED(hr) || !settings) {
    Logger().warn("Failed to get WebView settings, non-client region support disabled");
    return false;
  }

  wil::com_ptr<ICoreWebView2Settings9> settings9;
  hr = settings->QueryInterface(IID_PPV_ARGS(&settings9));
  if (FAILED(hr) || !settings9) {
    Logger().warn("ICoreWebView2Settings9 unavailable, non-client region support disabled");
    return false;
  }

  hr = settings9->put_IsNonClientRegionSupportEnabled(TRUE);
  if (FAILED(hr)) {
    Logger().warn("Failed to enable non-client region support: {}", hr);
    return false;
  }

  Logger().info("WebView non-client region support enabled");
  return true;
}

auto setup_composition_non_client_support(
    ICoreWebView2CompositionController* composition_controller,
    core::webview::CoreResources& resources) -> void {
  if (!composition_controller) {
    resources.composition_controller4.reset();
    return;
  }

  auto hr =
      composition_controller->QueryInterface(IID_PPV_ARGS(resources.composition_controller4.put()));
  if (FAILED(hr) || !resources.composition_controller4) {
    Logger().warn("ICoreWebView2CompositionController4 unavailable, composition hit-test disabled");
    resources.composition_controller4.reset();
    return;
  }

  Logger().info("Composition non-client region interface enabled");
}

auto replace_composition_cursor(core::webview::CoreResources& resources, HCURSOR source_cursor)
    -> HRESULT {
  HCURSOR copied_cursor = nullptr;
  if (source_cursor) {
    copied_cursor = CopyCursor(source_cursor);
    if (!copied_cursor) {
      Logger().warn("Failed to copy WebView composition cursor: {}", GetLastError());
      return E_OUTOFMEMORY;
    }
  }

  if (resources.composition_cursor) {
    DestroyCursor(resources.composition_cursor);
  }
  resources.composition_cursor = copied_cursor;
  return S_OK;
}

auto setup_composition_cursor_support(core::AppState* state,
                                      ICoreWebView2CompositionController* composition_controller,
                                      core::webview::CoreResources& resources) -> void {
  resources.cursor_changed_token = {};

  if (!state || !composition_controller) {
    return;
  }

  auto handler = Microsoft::WRL::Callback<ICoreWebView2CursorChangedEventHandler>(
      [state](ICoreWebView2CompositionController* sender, IUnknown*) -> HRESULT {
        if (!state || !state->webview || !sender) {
          return S_OK;
        }

        HCURSOR webview_cursor = nullptr;
        auto hr = sender->get_Cursor(&webview_cursor);
        if (FAILED(hr)) {
          Logger().warn("Failed to get WebView composition cursor: {}", hr);
          return hr;
        }

        auto& resources = state->webview->resources;
        hr = replace_composition_cursor(resources, webview_cursor);
        if (FAILED(hr)) {
          return hr;
        }

        // 立即刷新当前指针；后续 WM_SETCURSOR 会继续从状态中应用同一个句柄。
        SetCursor(resources.composition_cursor ? resources.composition_cursor
                                               : LoadCursorW(nullptr, IDC_ARROW));
        return S_OK;
      });

  auto hr =
      composition_controller->add_CursorChanged(handler.Get(), &resources.cursor_changed_token);
  if (FAILED(hr)) {
    resources.cursor_changed_token = {};
    Logger().warn("Failed to enable WebView composition cursor synchronization: {}", hr);
    return;
  }

  Logger().info("WebView composition cursor synchronization enabled");
}

auto initialize_navigation(ICoreWebView2* webview, const std::wstring& initial_url) -> HRESULT {
  HRESULT hr = webview->Navigate(initial_url.c_str());
  if (FAILED(hr)) {
    Logger().error("Failed to navigate to initial URL: {}", hr);
    return hr;
  }

  Logger().info("WebView2 ready, navigating to: {}", utils::string::ToUtf8(initial_url));
  return S_OK;
}

auto consume_initial_navigation_reveal(core::webview::WebViewState& webview_state) -> void {
  auto reveal = std::exchange(webview_state.reveal_after_initial_navigation, {});
  if (!reveal) {
    return;
  }

  try {
    reveal();
  } catch (const std::exception& e) {
    Logger().error("Failed to reveal WebView window after initial navigation: {}", e.what());
  }
}

auto finalize_controller_initialization(core::AppState* state, ICoreWebView2Controller* controller,
                                        ICoreWebView2CompositionController* composition_controller)
    -> HRESULT {
  if (!state || !controller) return E_FAIL;

  auto& webview_state = *state->webview;
  auto& resources = webview_state.resources;

  resources.navigation_starting_token = {};
  resources.navigation_completed_token = {};
  resources.new_window_requested_token = {};
  resources.web_message_received_token = {};
  resources.cursor_changed_token = {};
  resources.webresource_requested_tokens.clear();
  resources.webview.reset();

  resources.controller = controller;
  resources.composition_controller = composition_controller;
  if (!composition_controller) {
    resources.composition_controller4.reset();
    clear_host_runtime(resources.host_runtime);
  }

  HRESULT hr = resources.controller->get_CoreWebView2(resources.webview.put());
  if (FAILED(hr)) {
    Logger().error("Failed to get CoreWebView2: {}", hr);
    return hr;
  }

  if (composition_controller) {
    auto& host_runtime = resources.host_runtime;
    if (!host_runtime.dcomp_root_visual || !host_runtime.dcomp_device) {
      Logger().error("Composition host runtime is not initialized");
      return E_FAIL;
    }

    hr = composition_controller->put_RootVisualTarget(host_runtime.dcomp_root_visual.get());
    if (FAILED(hr)) {
      Logger().error("Failed to set composition root visual target: {}", hr);
      return hr;
    }

    hr = host_runtime.dcomp_device->Commit();
    if (FAILED(hr)) {
      Logger().error("Failed to commit composition visual tree: {}", hr);
      return hr;
    }
  }

  auto* webview = resources.webview.get();
  auto* environment = resources.environment.get();

  RECT bounds = {0, 0, webview_state.window.width, webview_state.window.height};
  resources.controller->put_Bounds(bounds);

  auto [transparent_enabled, theme_mode] = read_background_mode(*state);
  apply_default_background(resources.controller.get(), transparent_enabled, theme_mode);

  hr = setup_navigation_events(state, webview, resources);
  if (FAILED(hr)) return hr;

  hr = setup_new_window_requested(state, webview, resources);
  if (FAILED(hr)) return hr;

  hr = setup_message_handler(state, webview, resources);
  if (FAILED(hr)) return hr;

  hr = setup_virtual_host_mapping(webview, webview_state.config);
  if (FAILED(hr)) {
    if (core::build_config::is_debug_build()) {
      Logger().warn("Virtual host mapping failed in debug mode, continuing with dev server");
    } else {
      return hr;
    }
  }

  hr = apply_registered_virtual_host_folder_mappings(*state, webview);
  if (FAILED(hr) && !core::build_config::is_debug_build()) {
    Logger().warn("Registered virtual host mapping restore failed: {}", hr);
  }

  hr = core::webview::static_content::setup_resource_interception(*state, webview, environment,
                                                                  resources, webview_state.config);
  if (FAILED(hr)) {
    Logger().warn("WebView resource interception setup failed: {}", hr);
  }

  hr = apply_registered_document_created_scripts(*state, webview);
  if (FAILED(hr)) {
    Logger().warn("Document-created script registration failed: {}", hr);
  }

  select_initial_url(webview_state);

  auto non_client_enabled = enable_non_client_region_support(webview);
  if (composition_controller && non_client_enabled) {
    setup_composition_non_client_support(composition_controller, resources);
  } else {
    resources.composition_controller4.reset();
  }
  setup_composition_cursor_support(state, composition_controller, resources);

  hr = initialize_navigation(webview, webview_state.config.initial_url);
  if (FAILED(hr)) return hr;

  webview_state.is_ready = true;
  core::webview::rpc_bridge::initialize_rpc_bridge(*state);
  consume_initial_navigation_reveal(webview_state);

  return S_OK;
}

class CompositionControllerCompletedHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler> {
 private:
  core::AppState* m_state;

 public:
  explicit CompositionControllerCompletedHandler(core::AppState* state) : m_state(state) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result,
                                   ICoreWebView2CompositionController* composition_controller) {
    if (!m_state) return E_FAIL;
    if (FAILED(result)) {
      Logger().error("Failed to create WebView2 composition controller: {}", result);
      return result;
    }
    if (!composition_controller) {
      return E_POINTER;
    }

    wil::com_ptr<ICoreWebView2Controller> controller;
    auto hr = composition_controller->QueryInterface(IID_PPV_ARGS(&controller));
    if (FAILED(hr) || !controller) {
      Logger().error("Failed to cast composition controller to base controller: {}", hr);
      return FAILED(hr) ? hr : E_NOINTERFACE;
    }

    return finalize_controller_initialization(m_state, controller.get(), composition_controller);
  }
};

class HwndControllerCompletedHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 private:
  core::AppState* m_state;

 public:
  explicit HwndControllerCompletedHandler(core::AppState* state) : m_state(state) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) {
    if (!m_state) return E_FAIL;
    if (FAILED(result)) {
      Logger().error("Failed to create WebView2 HWND controller: {}", result);
      return result;
    }

    return finalize_controller_initialization(m_state, controller, nullptr);
  }
};

class EnvironmentCompletedHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
 private:
  core::AppState* m_state;
  HWND m_webview_hwnd;

 public:
  EnvironmentCompletedHandler(core::AppState* state, HWND webview_hwnd)
      : m_state(state), m_webview_hwnd(webview_hwnd) {}

  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) {
    if (!m_state) return E_FAIL;
    auto& webview_state = *m_state->webview;

    if (FAILED(result)) {
      Logger().error("Failed to create WebView2 environment: {}", result);
      return result;
    }

    webview_state.resources.environment = env;

    if (use_composition_host_from_settings(*m_state)) {
      Logger().info("WebView host mode resolved to Composition");

      auto create_host_result =
          create_composition_host(m_webview_hwnd, webview_state.resources.host_runtime);
      if (!create_host_result) {
        Logger().error("Failed to initialize composition host: {}", create_host_result.error());
        return E_FAIL;
      }

      wil::com_ptr<ICoreWebView2Environment3> env3;
      auto hr = env->QueryInterface(IID_PPV_ARGS(&env3));
      if (FAILED(hr) || !env3) {
        Logger().error(
            "ICoreWebView2Environment3 is unavailable; composition hosting not supported");
        clear_host_runtime(webview_state.resources.host_runtime);
        return FAILED(hr) ? hr : E_NOINTERFACE;
      }

      auto controller_handler =
          Microsoft::WRL::Make<CompositionControllerCompletedHandler>(m_state);
      hr = env3->CreateCoreWebView2CompositionController(m_webview_hwnd, controller_handler.Get());
      if (FAILED(hr)) {
        Logger().error("Failed to start composition controller creation: {}", hr);
        clear_host_runtime(webview_state.resources.host_runtime);
      }
      return hr;
    }

    Logger().info("WebView host mode resolved to HWND controller");
    clear_host_runtime(webview_state.resources.host_runtime);
    webview_state.resources.composition_controller.reset();
    webview_state.resources.composition_controller4.reset();

    auto controller_handler = Microsoft::WRL::Make<HwndControllerCompletedHandler>(m_state);
    auto hr = env->CreateCoreWebView2Controller(m_webview_hwnd, controller_handler.Get());
    if (FAILED(hr)) {
      Logger().error("Failed to start HWND controller creation: {}", hr);
    }
    return hr;
  }
};

}  // namespace core::webview::host::detail

namespace core::webview::host {

auto start_environment_creation(core::AppState& state, HWND webview_hwnd)
    -> std::expected<void, std::string> {
  try {
    auto app_data_dir_result = utils::path::GetAppDataDirectory();
    if (!app_data_dir_result) {
      return std::unexpected("Failed to get app data directory: " + app_data_dir_result.error());
    }

    auto configured_user_data_folder = std::filesystem::path(
        state.webview->config.user_data_folder.empty() ? L"webview2"
                                                       : state.webview->config.user_data_folder);
    auto user_data_folder = configured_user_data_folder.is_absolute()
                                ? configured_user_data_folder
                                : app_data_dir_result.value() / configured_user_data_folder;

    auto ensure_result = utils::path::EnsureDirectoryExists(user_data_folder);
    if (!ensure_result) {
      return std::unexpected("Failed to create WebView2 user data directory: " +
                             ensure_result.error());
    }

    state.webview->resources.user_data_folder = user_data_folder.wstring();

    auto environment_handler =
        Microsoft::WRL::Make<detail::EnvironmentCompletedHandler>(&state, webview_hwnd);

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, state.webview->resources.user_data_folder.c_str(), nullptr,
        environment_handler.Get());
    THROW_IF_FAILED(hr);

    return {};
  } catch (const wil::ResultException& e) {
    auto error_msg =
        std::format("Failed to initialize WebView2 environment: {} (HRESULT: 0x{:08X})", e.what(),
                    static_cast<unsigned>(e.GetErrorCode()));
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  } catch (const std::exception& e) {
    auto error_msg =
        std::format("Unexpected error during WebView2 environment creation: {}", e.what());
    Logger().error(error_msg);
    return std::unexpected(error_msg);
  }
}

auto reset_host_runtime(core::AppState& state) -> void {
  if (!state.webview) return;
  detail::clear_host_runtime(state.webview->resources.host_runtime);
}

auto apply_background_mode_from_settings(core::AppState& state) -> void {
  auto* controller = state.webview->resources.controller.get();
  if (!controller) {
    Logger().debug("Skip applying WebView background mode: controller is not ready");
    return;
  }

  auto [transparent_enabled, theme_mode] = detail::read_background_mode(state);
  detail::apply_default_background(controller, transparent_enabled, theme_mode);
}

auto get_loading_background_color(core::AppState& state) -> COLORREF {
  auto [transparent_enabled, theme_mode] = detail::read_background_mode(state);
  (void)transparent_enabled;

  auto color = detail::resolve_opaque_background_color(theme_mode);
  return RGB(color.R, color.G, color.B);
}

}  // namespace core::webview::host
