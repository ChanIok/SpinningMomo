#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"

namespace features::preview::interaction {

// 结束会话时释放鼠标捕获并恢复任务栏，不再提交待处理的游戏窗口移动。
auto cancel_interaction(core::AppState& state) -> void;

// 处理预览窗口的鼠标拖拽、视口定位、滚轮缩放与边框调整消息。
// 返回值：first 为 true 表示已处理消息，为 false 表示交由默认窗口过程处理。
auto handle_interaction_message(core::AppState& state, HWND hwnd, UINT message, WPARAM wParam,
                                LPARAM lParam) -> std::pair<bool, LRESULT>;

}  // namespace features::preview::interaction
