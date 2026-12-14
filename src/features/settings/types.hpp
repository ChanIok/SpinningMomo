#pragma once

#include "vendor/std.hpp"

#include "vendor/rfl.hpp"

namespace features::settings {

// 当前设置版本
constexpr int CURRENT_SETTINGS_VERSION = 1;
// 当前欢迎流程版本（用于控制是否需要重新引导）
constexpr int CURRENT_ONBOARDING_FLOW_VERSION = 1;

// Web 主题设置
struct WebThemeSettings {
  std::string mode = "light";  // "light" | "dark"（历史配置可能仍为 system，前端按亮色解析）
  std::string custom_css = "";
  bool menu_blur = false;              // 弹出菜单和面板毛玻璃模糊效果
  bool enable_rounded_corners = true;  // 界面圆角效果（Win10 系统下默认初始化为 false）
  bool enable_animations = true;       // 页面切换、弹出层和布局过渡动画
};

// Web 背景设置
struct WebBackgroundSettings {
  std::string type = "none";  // "none" | "image"
  std::string image_file_name = "";
  int background_blur_amount = 0;   // 0 - 100
  double background_opacity = 1.0;  // 0.0 - 1.0
  std::vector<std::string> overlay_colors = {
      "#F8F0E3"};  // 与前端浅色首个叠加预设（peach）一致，1-4 色
  std::string primary_color = "#F59E0B";
  double overlay_opacity = 0.8;  // 0.0 - 1.0
  double surface_opacity = 1.0;  // 0.0 - 1.0
};

struct BackgroundAnalysisParams {
  std::string image_file_name;
  std::int32_t overlay_mode = 2;  // 1 - 4
};

struct BackgroundAnalysisResult {
  std::string theme_mode = "dark";  // "light" | "dark"
  std::string primary_color = "#FBBF24";
  std::vector<std::string> overlay_colors;
  double brightness = 0.0;  // 0 - 1
};

struct BackgroundImportParams {
  std::string source_path;
};

struct BackgroundImportResult {
  std::string image_file_name;
};

struct BackgroundRemoveParams {
  std::string image_file_name;
};

struct BackgroundRemoveResult {
  bool removed = false;
};

struct CompositionGuidesSettings {
  bool enabled = false;
  bool thirds = true;
  bool center = false;
  bool diagonals = false;
  bool golden_ratio = false;
  bool golden_spiral = false;
  std::string spiral_direction = "topRight";
  std::string frame_ratio = "none";

  bool operator==(const CompositionGuidesSettings&) const = default;
};

// 完整的应用设置（重构后的结构）
struct AppSettings {
  int version = CURRENT_SETTINGS_VERSION;

  // app 分组 - 应用核心设置
  struct App {
    bool always_run_as_admin = true;          // 始终以管理员权限运行
    bool prefer_high_performance_gpu = true;  // 新建捕获与渲染设备时优先使用高性能 GPU

    // 局域网图库访问设置；令牌单独保存在 HTTP 服务配置中，不进入 AppSettings。
    struct LanAccess {
      // 修改后立即切换 HTTP 服务的监听范围。
      bool enabled = false;
      // 保存稳定的适配器 ID；为空时由后端自动排序选择地址。
      std::string preferred_adapter_id;
    } lan_access;

    // 首次引导设置
    struct Onboarding {
      // 默认为 true，避免老用户升级时被强制进入引导；首次创建配置时会改写为 false
      bool completed = true;
      int flow_version = CURRENT_ONBOARDING_FLOW_VERSION;
    } onboarding;

    // 快捷键设置
    // 修饰键值: MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4, MOD_WIN=8
    struct Hotkey {
      struct FloatingWindow {
        int modifiers = 2;  // MOD_CONTROL (Ctrl)
        int key = 192;      // VK_OEM_3 (`)
      } floating_window;

      struct Screenshot {
        int modifiers = 0;  // 无修饰键
        int key = 0x7A;     // VK_F11 (F11) - PrintScreen(0x2C) 可能被系统截图功能拦截
      } screenshot;

      struct Recording {
        int modifiers = 0;  // 无修饰键
        int key = 0x77;     // VK_F8 (F8)
      } recording;

      struct CompositionGuides {
        int modifiers = 0;
        int key = 0;
      } composition_guides;
    } hotkey;

    // 语言设置
    struct Language {
      std::string current = "zh-CN";  // zh-CN, en-US
    } language;

    // 日志设置
    struct Logger {
      std::string level = "INFO";  // DEBUG, INFO, ERROR
    } logger;
  } app;

  // window 分组 - 窗口相关设置
  struct Window {
    std::string monitor_device_path = "";            // 空表示跟随悬浮窗，否则固定到显示器设备路径
    bool use_virtual_display_overlay = false;        // 叠加层启用虚拟显示器承载模式
    std::string virtual_display_device_path = "";    // 虚拟显示器设备路径
    std::string target_title = "";                   // 目标窗口标题
    bool center_lock_cursor = false;                 // 锁鼠时强制居中
    bool enable_layered_capture_workaround = false;  // 超屏时临时启用 layered 捕获兼容方案
    bool align_window_size_to_8 = true;              // 调整窗口时将宽高对齐到 8 的倍数
    bool use_resolution_short_edge = false;          // 分辨率预设按短边计算

    // 重置窗口尺寸偏好（0 表示跟随屏幕）
    struct ResetResolution {
      int width = 0;
      int height = 0;
    } reset_resolution;
  } window;

  // features 分组 - 功能特性设置
  struct Features {
    CompositionGuidesSettings composition_guides;
    std::string output_dir_path = "";  // 统一输出目录（截图+录制），空=默认 Videos/SpinningMomo
    bool organize_output_by_window_title = false;  // 按目标窗口标题创建输出子目录
    std::string external_album_path = "";          // 外部游戏相册目录路径（为空时回退到输出目录）
    std::string saved_file_view_action =
        "default_app";  // 保存成功通知点击“查看”后的行为: "default_app" | "reveal_in_explorer"

    // ADB 模式配置。ADB 设备是否正在使用由悬浮窗命令控制；自动模式只查找正在运行的
    // MuMu v5+、雷电或蓝叠，其他设备通过 adb_path 配置。
    struct AdbMode {
      bool use_custom_adb_path = false;  // 是否使用用户指定的 ADB 可执行文件
      std::string adb_path = "";         // 自定义 ADB 可执行文件路径
      std::string host = "127.0.0.1";
      int port = 7555;
      std::string serial = "";  // 为空时使用 host:port 对应的设备
      bool auto_connect = false;

      // ADB 录制专属配置
      std::uint32_t record_bitrate = 40'000'000;  // 目标平均码率 (bps)，默认 40Mbps (VBR)
      std::uint32_t record_fps = 60;              // 录制最大帧率，默认 60
      std::string record_codec = "h264";          // 录制编码格式: "h264" | "h265"

      // ADB 分辨率预设按长边计算。模拟器/真机对长边有上限（如 1920），按短边模式下
      // 21:9 会被推到 2520×1080 导致 wm size 失败；按长边则固定长边（如 1080p 长边 1920）。
      bool use_resolution_long_edge = true;
    } adb_mode;

    struct Screenshot {
      std::string file_format = "png";  // 静态截图保存格式: "png" | "jpeg"
      bool enable_hdr = false;          // 目标屏为 HDR 时保存 Ultra HDR JPEG
      bool save_jxr = false;            // HDR 截图时同时保存无损 JPEG XR
      bool capture_client_area = true;  // 是否只捕获客户区（无边框）
    } screenshot;

    // 黑边模式设置
    struct Letterbox {
      bool enabled = false;  // 是否启用黑边模式
    } letterbox;

    // 录制功能设置
    struct Recording {
      std::uint32_t fps = 60;              // 帧率
      std::uint32_t bitrate = 80'000'000;  // 比特率 (bps)，默认 80Mbps，CBR 模式使用
      std::uint32_t quality = 80;          // 质量值 (0-100)，VBR 模式使用
      std::uint32_t qp = 23;               // 量化参数 (0-51)，ManualQP 模式使用
      std::string rate_control = "vbr";    // 码率控制模式: "cbr" | "vbr" | "manual_qp"
      std::string encoder_mode = "auto";   // 编码器模式: "auto" | "gpu" | "cpu"
      std::string codec = "h264";          // 视频编码格式: "h264" | "h265"
      bool enable_hdr = false;             // 目标屏为 HDR 时录制 HEVC HDR10（GPU + H.265）
      bool capture_client_area = true;     // 是否只捕获客户区（无边框）
      bool capture_cursor = false;         // 是否捕获鼠标指针
      bool auto_restart_on_resize = true;  // 尺寸变化时是否自动切段重启录制

      // 音频配置
      std::string audio_source = "system";    // 音频源: "none" | "system" | "game_only"
      std::uint32_t audio_bitrate = 192'000;  // 音频码率 (bps)，默认 192kbps
    } recording;
  } features;

  // update 分组 - 更新设置
  struct Update {
    bool auto_check = true;            // 是否自动检查更新
    bool auto_update_on_exit = false;  // 是否在退出时自动更新

    // 版本检查URL（Cloudflare Pages）
    std::string version_url = "https://spin.infinitymomo.com/version.txt";

    // 下载源配置（按优先级排序）
    struct DownloadSource {
      std::string name;          // 源名称
      std::string url_template;  // URL模板，支持 {version} 和 {filename} 占位符
    };

    std::vector<DownloadSource> download_sources = {
        {"GitHub", "https://github.com/ChanIok/SpinningMomo/releases/download/v{0}/{1}"},
        {"Mirror", "https://r2.infinitymomo.com/releases/v{0}/{1}"},
        {"CNB", "https://cnb.cool/infinitymomo/SpinningMomo/-/releases/download/v{0}/{1}"}};
  } update;

  // ui 分组 - UI界面设置
  struct UI {
    // 应用菜单配置
    struct AppMenu {
      // 启用的功能项（有则启用，顺序即菜单显示顺序）
      std::vector<std::string> features = {
          "screenshot.capture", "recording.toggle",   "preview.toggle",
          "overlay.toggle",     "window.reset",       "app.main",
          "app.exit",           "output.open_folder", "external_album.open_folder",
          "letterbox.toggle", "composition_guides.toggle"};
      // 启用的比例列表（顺序即为菜单显示顺序）
      std::vector<std::string> aspect_ratios = {"21:9", "16:9", "3:2", "1:1", "3:4", "2:3", "9:16"};
      // 启用的分辨率列表（顺序即为菜单显示顺序）
      std::vector<std::string> resolutions = {"Default", "1080p", "2K", "4K", "6K", "8K", "12K"};
    } app_menu;

    // 浮窗布局配置
    struct FloatingWindowLayout {
      int base_item_height = 24;
      int base_title_height = 26;
      int base_separator_height = 0;
      int base_font_size = 12;
      int base_text_padding = 12;
      int base_indicator_width = 3;
      int base_ratio_column_width = 60;
      int base_resolution_column_width = 70;
      int base_settings_column_width = 80;
      int base_scroll_indicator_width = 3;  // 滚动条宽度
      int max_visible_rows = 7;             // 每列可见行数，下限 1
    } floating_window_layout;

    // 浮窗颜色配置
    struct FloatingWindowColors {
      std::string background = "#1f1f1fB3";
      std::string separator = "#333333B3";
      std::string text = "#D8D8D8FF";
      std::string indicator = "#FBBF24FF";
      std::string hover = "#505050CC";
      std::string title_bar = "#1f1f1fB3";
      std::string scroll_indicator = "#808080CC";  // 滚动条颜色
    } floating_window_colors;

    // 浮窗主题模式
    std::string floating_window_theme_mode = "dark";

    // WebView 主窗口尺寸和位置（持久化）
    // x/y 为 -1 表示未保存过，首次启动时居中
    struct WebViewWindow {
      int width = 1080;
      int height = 720;
      int x = -1;
      int y = -1;
      bool enable_transparent_background = false;
    } webview_window;

    // Web UI 设置
    WebThemeSettings web_theme;
    WebBackgroundSettings background;
  } ui;

  // 拓展配置
  struct Extensions {
    struct InfinityNikki {
      bool enable = false;
      std::string game_dir = "";
      bool gallery_guide_seen = false;
      bool allow_online_photo_metadata_extract = false;
      bool manage_media_hardlinks = false;
    } infinity_nikki;
  } extensions;
};

// 设置变更事件数据
struct SettingsChangeData {
  AppSettings old_settings;
  AppSettings new_settings;
  std::string change_description;
};

// 获取设置
struct GetSettingsParams {
  // 空结构体，未来可扩展
};

using GetSettingsResult = AppSettings;

using UpdateSettingsParams = AppSettings;

struct UpdateSettingsResult {
  bool success;
  std::string message;
};

// 局部更新设置（JSON Merge Patch 风格，不支持字段删除）
struct PatchSettingsParams {
  rfl::Generic::Object patch;
};

using PatchSettingsResult = UpdateSettingsResult;

}  // namespace features::settings
