#pragma once

#include "vendor/std.hpp"

#include "features/overlay/types.hpp"

namespace features::overlay {

// 叠加层完整状态，按生命周期分为三层：
// 1. host：跨会话复用的窗口与 D3D/WGC 宿主资源（停机后 3 秒延迟清理）
// 2. session：单次运行的会话态（停机时统一清零）
// 3. virtual_display_env：虚拟屏分辨率快照（跨越窗口缩小迁回的短暂过渡期）
struct OverlayState {
  bool enabled = false;             // 用户是否启用叠加层模式
  bool use_letterbox_mode = false;  // 是否以全屏黑边模式呈现

  HostState host;
  SessionState session;
  VirtualDisplayEnv virtual_display_env;
};

}  // namespace features::overlay
