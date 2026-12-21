#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "features/composition_guides/geometry.hpp"

namespace features::composition_guides {

struct CompositionGuidesState {
  // 渲染回调只读取不可变快照，窗口与钩子均由主线程管理。
  std::atomic<std::shared_ptr<const Options>> options;
  HWND hwnd{};
  HWND target{};
  RECT source{};
  SIZE size{};
  UINT dpi{};
  std::wstring title;
  HWINEVENTHOOK foreground{};
  HWINEVENTHOOK location{};
  HWINEVENTHOOK minimize{};
  HWINEVENTHOOK name_change{};
  HWINEVENTHOOK destroy{};
};

}  // namespace features::composition_guides
