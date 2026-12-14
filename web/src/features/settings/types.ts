// 功能描述符（从后端获取）
export interface FeatureDescriptor {
  id: string // 唯一标识
  i18nKey: string // i18n 键
  isToggle: boolean // 是否为切换类型
}

// 菜单项（用于显示和编辑）
export interface MenuItem {
  id: string // 项目 ID
  enabled: boolean // 是否启用
  order?: number // 显示顺序（-1 表示未启用/无顺序）
}

// 运行时能力信息（来自后端 runtime_info.get）
export interface RuntimeCapabilities {
  isDebugBuild: boolean
  version: string
  majorVersion: number
  minorVersion: number
  patchVersion: number
  buildNumber: number
  osName: string
  osMajorVersion: number
  osMinorVersion: number
  osBuildNumber: number
  isWebview2Available: boolean
  webview2Version: string
  isCaptureSupported: boolean
  isCursorCaptureControlSupported: boolean
  isBorderControlSupported: boolean
  isProcessLoopbackAudioSupported: boolean
  appDataDir: string
}

// 当前欢迎流程版本
export const CURRENT_ONBOARDING_FLOW_VERSION = 1

// Web 主题模式（页面主题）
export type WebThemeMode = 'light' | 'dark' | 'system'

// 浮窗主题模式
export type FloatingWindowThemeMode = 'dark' | 'light'

// 浮窗颜色配置
export interface FloatingWindowColors {
  background: string // 主背景色 (包含透明度)
  separator: string // 分隔线颜色 (包含透明度)
  text: string // 文字颜色 (包含透明度)
  indicator: string // 指示器颜色 (包含透明度)
  hover: string // 悬停背景色 (包含透明度)
  titleBar: string // 标题栏颜色 (包含透明度)
  scrollIndicator: string // 滚动条颜色 (包含透明度)
}

// Web 背景设置
export interface WebBackgroundSettings {
  type: 'none' | 'image'
  imageFileName: string
  backgroundBlurAmount: number
  backgroundOpacity: number
  overlayColors: string[]
  primaryColor: string
  overlayOpacity: number
  surfaceOpacity: number
}

// Web 主题设置
export interface WebThemeSettings {
  mode: WebThemeMode
  customCss: string
  menuBlur: boolean
  enableRoundedCorners: boolean
  enableAnimations: boolean
}

// 深色主题颜色配置
export const DARK_FLOATING_WINDOW_COLORS: FloatingWindowColors = {
  background: '#1f1f1fB3',
  separator: '#333333B3',
  text: '#D8D8D8FF',
  indicator: '#FBBF24FF',
  hover: '#505050CC',
  titleBar: '#1f1f1fB3',
  scrollIndicator: '#808080CC',
}

// 浅色主题颜色配置
export const LIGHT_FLOATING_WINDOW_COLORS: FloatingWindowColors = {
  background: '#F5F5F5CC',
  separator: '#E5E5E5CC',
  text: '#2E2E2EFF',
  indicator: '#F59E0BFF',
  hover: '#E5E5E5CC',
  titleBar: '#F5F5F5CC',
  scrollIndicator: '#BDBDBDCC',
}

// 浮窗布局配置
export interface FloatingWindowLayout {
  baseItemHeight: number
  baseTitleHeight: number
  baseSeparatorHeight: number
  baseFontSize: number
  baseTextPadding: number
  baseIndicatorWidth: number
  baseRatioColumnWidth: number
  baseResolutionColumnWidth: number
  baseSettingsColumnWidth: number
  baseScrollIndicatorWidth: number
  maxVisibleRows: number
}

// 完整的应用设置类型
export interface AppSettings {
  version: number

  // app 分组 - 应用核心设置
  app: {
    // 始终以管理员权限运行
    alwaysRunAsAdmin: boolean
    preferHighPerformanceGpu: boolean // 新建捕获与渲染设备时优先使用高性能 GPU

    // 局域网图库访问设置；访问令牌由后端单独管理。
    lanAccess: {
      enabled: boolean // 是否监听局域网接口
      preferredAdapterId: string // 生成链接时优先展示的稳定适配器 ID
    }

    // 首次引导
    onboarding: {
      completed: boolean
      flowVersion: number
    }

    // 快捷键设置
    hotkey: {
      floatingWindow: {
        modifiers: number // MOD_CONTROL = 2
        key: number // VK_OEM_3 (`) = 192
      }
      screenshot: {
        modifiers: number // 无修饰键 = 0
        key: number // VK_F11 = 122
      }
      compositionGuides: { modifiers: number; key: number }
      recording: {
        modifiers: number // 无修饰键 = 0
        key: number // VK_F8 = 119
      }
    }

    // 语言设置
    language: {
      current: string // zh-CN, en-US
    }

    // 日志设置
    logger: {
      level: string // DEBUG, INFO, ERROR
    }
  }

  // window 分组 - 窗口相关设置
  window: {
    monitorDevicePath: string // 空表示跟随悬浮窗，否则固定到显示器设备路径
    useVirtualDisplayOverlay: boolean // 叠加层启用虚拟显示器承载模式
    virtualDisplayDevicePath: string // 虚拟显示器设备路径
    targetTitle: string // 目标窗口标题
    centerLockCursor: boolean // 锁鼠时强制居中
    enableLayeredCaptureWorkaround: boolean // 超屏时临时启用 layered 捕获兼容方案
    alignWindowSizeTo8: boolean // 调整窗口时将宽高对齐到 8 的倍数
    useResolutionShortEdge: boolean // 分辨率预设按短边计算
    resetResolution: {
      width: number // 重置窗口宽度，0=跟随屏幕
      height: number // 重置窗口高度，0=跟随屏幕
    }
  }

  // features 分组 - 功能特性设置
  features: {
    outputDirPath: string // 统一输出目录（截图+录制），空=默认 Videos/SpinningMomo
    organizeOutputByWindowTitle: boolean // 按目标窗口标题创建输出子目录
    externalAlbumPath: string // 外部游戏相册目录路径（为空时回退到输出目录）
    savedFileViewAction: 'default_app' | 'reveal_in_explorer' // 保存成功通知点击“查看”后的行为

    adbMode: {
      useCustomAdbPath: boolean
      adbPath: string // 自定义 ADB 可执行文件路径
      host: string
      port: number
      serial: string
      autoConnect: boolean
      useResolutionLongEdge: boolean // 分辨率预设按长边计算，规避设备长边上限，默认 true
      recordBitrate: number // 目标平均码率 (bps)，默认 40000000 (40 Mbps)
      recordFps: number // 录制最大帧率，默认 60
      recordCodec: 'h264' | 'h265' // 录制编码格式，默认 'h264'
    }

    screenshot: {
      fileFormat: 'png' | 'jpeg'
      enableHdr: boolean
      saveJxr: boolean
      captureClientArea: boolean
    }

    compositionGuides: {
      enabled: boolean
      thirds: boolean
      center: boolean
      diagonals: boolean
      goldenRatio: boolean
      goldenSpiral: boolean
      spiralDirection: 'topLeft' | 'topRight' | 'bottomLeft' | 'bottomRight'
      frameRatio: 'none' | '1:1' | '3:4' | '4:5' | '9:16' | '4:3' | '3:2' | '16:9' | '21:9' | '2.35:1'
    }

    // 黑边模式设置
    letterbox: {
      enabled: boolean // 是否启用黑边模式
    }

    // 录制功能设置
    recording: {
      fps: number // 帧率: 30, 60, 120
      bitrate: number // 比特率 (bps)，CBR 模式使用
      quality: number // 质量值 (0-100)，VBR 模式使用
      qp: number // 量化参数 (0-51)，ManualQP 模式使用
      rateControl: 'cbr' | 'vbr' | 'manual_qp' // 码率控制模式（默认 VBR）
      encoderMode: 'auto' | 'gpu' | 'cpu' // 编码器模式
      codec: 'h264' | 'h265' // 视频编码格式
      enableHdr: boolean // 目标屏为 HDR 时录制 HEVC HDR10（GPU + H.265）
      captureClientArea: boolean // 是否只捕获客户区（无边框）
      captureCursor: boolean // 是否捕获鼠标指针
      autoRestartOnResize: boolean // 尺寸变化时是否自动切段重启录制
      audioSource: 'none' | 'system' | 'game_only' // 音频源
      audioBitrate: number // 音频码率 (bps)
    }
  }

  // update 分组 - 更新设置
  update: {
    autoCheck: boolean // 是否自动检查更新
    autoUpdateOnExit: boolean // 是否在退出时自动更新
    versionUrl: string // 版本检查URL（Cloudflare Pages）
    downloadSources: Array<{
      name: string // 源名称
      urlTemplate: string // URL模板，支持 {version} 和 {filename} 占位符
    }>
  }

  // ui 分组 - UI界面设置
  ui: {
    // 应用菜单配置
    appMenu: {
      features: string[] // 启用的功能项（有则启用，顺序即菜单显示顺序）
      aspectRatios: string[] // 启用的比例列表
      resolutions: string[] // 启用的分辨率列表
    }

    // 浮窗布局配置
    floatingWindowLayout: FloatingWindowLayout

    // 浮窗颜色配置
    floatingWindowColors: FloatingWindowColors

    // 浮窗主题模式
    floatingWindowThemeMode: FloatingWindowThemeMode

    // WebView 主窗口尺寸和位置（持久化）
    // x/y 为 -1 表示未保存过，首次启动时居中
    webviewWindow: {
      width: number
      height: number
      x: number
      y: number
      enableTransparentBackground: boolean
    }

    // Web UI 设置
    webTheme: WebThemeSettings
    background: WebBackgroundSettings
  }

  // 拓展配置
  extensions: {
    infinityNikki: {
      enable: boolean
      gameDir: string
      galleryGuideSeen: boolean
      allowOnlinePhotoMetadataExtract: boolean
      manageMediaHardlinks: boolean
    }
  }
}

// 默认设置值
export const DEFAULT_APP_SETTINGS: AppSettings = {
  version: 1,

  // app 设置
  app: {
    alwaysRunAsAdmin: true,
    preferHighPerformanceGpu: true,
    lanAccess: {
      enabled: false,
      preferredAdapterId: '',
    },
    onboarding: {
      completed: true,
      flowVersion: CURRENT_ONBOARDING_FLOW_VERSION,
    },
    hotkey: {
      floatingWindow: {
        modifiers: 2, // MOD_CONTROL
        key: 192, // VK_OEM_3 (`)
      },
      screenshot: {
        modifiers: 0, // 无修饰键
        key: 122, // VK_F11
      },
      compositionGuides: { modifiers: 0, key: 0 },
      recording: {
        modifiers: 0, // 无修饰键
        key: 119, // VK_F8
      },
    },
    language: {
      current: 'zh-CN',
    },
    logger: {
      level: 'INFO',
    },
  },

  // window 设置
  window: {
    monitorDevicePath: '',
    useVirtualDisplayOverlay: false,
    virtualDisplayDevicePath: '',
    targetTitle: '',
    centerLockCursor: false,
    enableLayeredCaptureWorkaround: false,
    alignWindowSizeTo8: true,
    useResolutionShortEdge: false,
    resetResolution: {
      width: 0,
      height: 0,
    },
  },

  // features 设置
  features: {
    outputDirPath: '',
    organizeOutputByWindowTitle: false,
    externalAlbumPath: '',
    savedFileViewAction: 'default_app',
    adbMode: {
      useCustomAdbPath: false,
      adbPath: '',
      host: '127.0.0.1',
      port: 7555,
      serial: '',
      autoConnect: false,
      useResolutionLongEdge: true,
      recordBitrate: 40000000,
      recordFps: 60,
      recordCodec: 'h264',
    },
    screenshot: {
      fileFormat: 'png',
      enableHdr: false,
      saveJxr: false,
      captureClientArea: true,
    },
    compositionGuides: {
      enabled: false,
      thirds: true,
      center: false,
      diagonals: false,
      goldenRatio: false,
      goldenSpiral: false,
      spiralDirection: 'topRight',
      frameRatio: 'none',
    },
    letterbox: {
      enabled: false,
    },
    recording: {
      fps: 60,
      bitrate: 80000000,
      quality: 80,
      qp: 23,
      rateControl: 'vbr',
      encoderMode: 'auto',
      codec: 'h264',
      enableHdr: false,
      captureClientArea: true,
      captureCursor: false,
      autoRestartOnResize: true,
      audioSource: 'system',
      audioBitrate: 192000,
    },
  },

  // update 设置
  update: {
    autoCheck: true,
    autoUpdateOnExit: false,
    versionUrl: 'https://spin.infinitymomo.com/version.txt',
    downloadSources: [
      {
        name: 'GitHub',
        urlTemplate: 'https://github.com/ChanIok/SpinningMomo/releases/download/v{0}/{1}',
      },
      {
        name: 'Mirror',
        urlTemplate: 'https://r2.infinitymomo.com/releases/v{0}/{1}',
      },
      {
        name: 'CNB',
        urlTemplate: 'https://cnb.cool/infinitymomo/SpinningMomo/-/releases/download/v{0}/{1}',
      },
    ],
  },

  // ui 设置
  ui: {
    appMenu: {
      features: [
        'screenshot.capture',
        'recording.toggle',
        'preview.toggle',
        'overlay.toggle',
        'window.reset',
        'app.main',
        'app.exit',
        'output.open_folder',
        'external_album.open_folder',
        'letterbox.toggle',
        'composition_guides.toggle',
      ],
      aspectRatios: ['21:9', '16:9', '3:2', '1:1', '3:4', '2:3', '9:16'],
      resolutions: ['Default', '1080p', '2K', '4K', '6K', '8K', '12K'],
    },
    floatingWindowLayout: {
      baseItemHeight: 24,
      baseTitleHeight: 26,
      baseSeparatorHeight: 0,
      baseFontSize: 12,
      baseTextPadding: 12,
      baseIndicatorWidth: 3,
      baseRatioColumnWidth: 60,
      baseResolutionColumnWidth: 70,
      baseSettingsColumnWidth: 80,
      baseScrollIndicatorWidth: 3,
      maxVisibleRows: 7,
    },
    floatingWindowColors: DARK_FLOATING_WINDOW_COLORS,
    floatingWindowThemeMode: 'dark',
    webviewWindow: {
      width: 1080,
      height: 720,
      x: -1,
      y: -1,
      enableTransparentBackground: false,
    },
    webTheme: {
      mode: 'light',
      customCss: '',
      menuBlur: false,
      enableRoundedCorners: true,
      enableAnimations: true,
    },
    background: {
      type: 'none',
      imageFileName: '',
      backgroundBlurAmount: 0,
      backgroundOpacity: 1,
      // 与 overlayPalette 中首个浅色预设（peach）一致
      overlayColors: ['#F8F0E3'],
      primaryColor: '#C66900',
      overlayOpacity: 0.8,
      surfaceOpacity: 1,
    },
  },

  extensions: {
    infinityNikki: {
      enable: false,
      gameDir: '',
      galleryGuideSeen: false,
      allowOnlinePhotoMetadataExtract: false,
      manageMediaHardlinks: false,
    },
  },
} as const
