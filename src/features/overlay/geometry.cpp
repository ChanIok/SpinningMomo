#include "features/overlay/geometry.hpp"

#include "vendor/std.hpp"

#include "vendor/windows.hpp"

namespace features::overlay::geometry {

auto calculate_overlay_dimensions(int game_width, int game_height, int screen_width,
                                  int screen_height) -> std::pair<int, int> {
  double aspect_ratio = static_cast<double>(game_width) / game_height;

  int window_width = 0;
  int window_height = 0;
  if (game_width * screen_height <= screen_width * game_height) {
    window_height = screen_height;
    window_width = static_cast<int>(screen_height * aspect_ratio);
  } else {
    window_width = screen_width;
    window_height = static_cast<int>(screen_width / aspect_ratio);
  }

  return {window_width, window_height};
}

auto should_use_overlay(int game_width, int game_height, int screen_width, int screen_height)
    -> bool {
  constexpr int kMaxOverlaySourceDimension = 30720;
  if (game_width <= 0 || game_height <= 0 || screen_width <= 0 || screen_height <= 0 ||
      game_width > kMaxOverlaySourceDimension || game_height > kMaxOverlaySourceDimension) {
    return false;
  }
  return game_width > screen_width || game_height > screen_height;
}

auto get_window_dimensions(HWND hwnd) -> std::expected<std::pair<int, int>, std::string> {
  RECT rect{};
  if (!GetClientRect(hwnd, &rect)) {
    DWORD error = GetLastError();
    return std::unexpected(std::format("Failed to get client rect. Error: {}", error));
  }

  return std::make_pair(rect.right - rect.left, rect.bottom - rect.top);
}

auto get_target_client_rect_screen(HWND target_window) -> std::optional<RECT> {
  if (!target_window || !IsWindow(target_window)) {
    return std::nullopt;
  }

  RECT client_rect{};
  if (!GetClientRect(target_window, &client_rect)) {
    return std::nullopt;
  }

  POINT top_left{client_rect.left, client_rect.top};
  POINT bottom_right{client_rect.right, client_rect.bottom};
  if (!ClientToScreen(target_window, &top_left) || !ClientToScreen(target_window, &bottom_right)) {
    return std::nullopt;
  }

  if (bottom_right.x <= top_left.x || bottom_right.y <= top_left.y) {
    return std::nullopt;
  }

  return RECT{
      .left = top_left.x,
      .top = top_left.y,
      .right = bottom_right.x,
      .bottom = bottom_right.y,
  };
}

auto calculate_letterbox_area(int screen_width, int screen_height, int game_width, int game_height)
    -> std::tuple<int, int, int, int> {
  float game_aspect = static_cast<float>(game_width) / game_height;
  float screen_aspect = static_cast<float>(screen_width) / screen_height;

  int content_left = 0;
  int content_top = 0;
  int content_width = 0;
  int content_height = 0;

  if (game_aspect > screen_aspect) {
    content_width = screen_width;
    content_height = static_cast<int>(screen_width / game_aspect);
    content_left = 0;
    content_top = (screen_height - content_height) / 2;
  } else if (game_aspect < screen_aspect) {
    content_width = static_cast<int>(screen_height * game_aspect);
    content_height = screen_height;
    content_left = (screen_width - content_width) / 2;
    content_top = 0;
  } else {
    content_width = screen_width;
    content_height = screen_height;
    content_left = 0;
    content_top = 0;
  }

  return std::make_tuple(content_left, content_top, content_width, content_height);
}

auto get_overlay_content_rect(const ViewingMetrics& layout, bool use_letterbox_mode)
    -> std::optional<RECT> {
  if (layout.screen_width <= 0 || layout.screen_height <= 0 || layout.window_width <= 0 ||
      layout.window_height <= 0) {
    return std::nullopt;
  }

  if (use_letterbox_mode && layout.cached_game_width > 0 && layout.cached_game_height > 0) {
    auto [content_left, content_top, content_width, content_height] =
        calculate_letterbox_area(layout.screen_width, layout.screen_height,
                                 layout.cached_game_width, layout.cached_game_height);
    if (content_width <= 0 || content_height <= 0) {
      return std::nullopt;
    }
    return RECT{
        .left = layout.screen_left + content_left,
        .top = layout.screen_top + content_top,
        .right = layout.screen_left + content_left + content_width,
        .bottom = layout.screen_top + content_top + content_height,
    };
  }

  const int overlay_left = layout.screen_left + (layout.screen_width - layout.window_width) / 2;
  const int overlay_top = layout.screen_top + (layout.screen_height - layout.window_height) / 2;
  return RECT{
      .left = overlay_left,
      .top = overlay_top,
      .right = overlay_left + layout.window_width,
      .bottom = overlay_top + layout.window_height,
  };
}

auto get_overlay_content_local_rect(const ViewingMetrics& layout, bool use_letterbox_mode)
    -> std::optional<RECT> {
  if (layout.window_width <= 0 || layout.window_height <= 0) {
    return std::nullopt;
  }

  if (use_letterbox_mode && layout.cached_game_width > 0 && layout.cached_game_height > 0) {
    auto [content_left, content_top, content_width, content_height] =
        calculate_letterbox_area(layout.screen_width, layout.screen_height,
                                 layout.cached_game_width, layout.cached_game_height);
    if (content_width <= 0 || content_height <= 0) {
      return std::nullopt;
    }
    return RECT{
        .left = content_left,
        .top = content_top,
        .right = content_left + content_width,
        .bottom = content_top + content_height,
    };
  }

  return RECT{
      .left = 0,
      .top = 0,
      .right = layout.window_width,
      .bottom = layout.window_height,
  };
}

auto is_point_in_rect(const POINT& pt, const RECT& rect, int expand) -> bool {
  return pt.x >= rect.left - expand && pt.x < rect.right + expand && pt.y >= rect.top - expand &&
         pt.y < rect.bottom + expand;
}

auto rects_equal(const RECT& a, const RECT& b) -> bool {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

auto point_to_relative(const POINT& pt, const RECT& rect) -> std::pair<double, double> {
  const LONG width = rect.right - rect.left;
  const LONG height = rect.bottom - rect.top;
  const double rel_x =
      (width > 1) ? std::clamp((pt.x - rect.left) / static_cast<double>(width - 1), 0.0, 1.0) : 0.5;
  const double rel_y =
      (height > 1) ? std::clamp((pt.y - rect.top) / static_cast<double>(height - 1), 0.0, 1.0)
                   : 0.5;
  return {rel_x, rel_y};
}

auto relative_to_point(double rel_x, double rel_y, const RECT& rect) -> POINT {
  const LONG width = std::max<LONG>(1, rect.right - rect.left);
  const LONG height = std::max<LONG>(1, rect.bottom - rect.top);
  const LONG x =
      rect.left + static_cast<LONG>(std::lround(std::clamp(rel_x, 0.0, 1.0) * (width - 1)));
  const LONG y =
      rect.top + static_cast<LONG>(std::lround(std::clamp(rel_y, 0.0, 1.0) * (height - 1)));
  return POINT{x, y};
}

}  // namespace features::overlay::geometry
