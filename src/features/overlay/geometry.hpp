#pragma once

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

#include "features/overlay/types.hpp"

namespace features::overlay::geometry {

// 计算非黑边模式下叠加层等比缩放尺寸
auto calculate_overlay_dimensions(int game_width, int game_height, int screen_width,
                                  int screen_height) -> std::pair<int, int>;

// 检查游戏窗口是否超出屏幕而需要叠加层
auto should_use_overlay(int game_width, int game_height, int screen_width, int screen_height)
    -> bool;

// 获取窗口客户区宽高
auto get_window_dimensions(HWND hwnd) -> std::expected<std::pair<int, int>, std::string>;

// 获取目标窗口客户区在虚拟桌面坐标系下的矩形
auto get_target_client_rect_screen(HWND target_window) -> std::optional<RECT>;

// 计算黑边模式下内容区在窗口内的位置和尺寸 (left, top, width, height)
auto calculate_letterbox_area(int screen_width, int screen_height, int game_width, int game_height)
    -> std::tuple<int, int, int, int>;

// 计算叠加层游戏画面内容区在屏幕坐标系下的矩形
auto get_overlay_content_rect(const ViewingMetrics& layout, bool use_letterbox_mode)
    -> std::optional<RECT>;

// 计算叠加层游戏画面内容区在 overlay_hwnd 客户区坐标系下的矩形
auto get_overlay_content_local_rect(const ViewingMetrics& layout, bool use_letterbox_mode)
    -> std::optional<RECT>;

auto is_point_in_rect(const POINT& pt, const RECT& rect, int expand = 0) -> bool;

auto rects_equal(const RECT& a, const RECT& b) -> bool;

auto point_to_relative(const POINT& pt, const RECT& rect) -> std::pair<double, double>;

auto relative_to_point(double rel_x, double rel_y, const RECT& rect) -> POINT;

}  // namespace features::overlay::geometry
