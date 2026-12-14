#include "features/composition_guides/geometry.hpp"

#include "vendor/std.hpp"

namespace features::composition_guides {
namespace {

auto aspect_ratio(std::string_view name) -> float {
  if (name == "1:1") return 1;
  if (name == "3:4") return 3.f / 4;
  if (name == "4:5") return 4.f / 5;
  if (name == "9:16") return 9.f / 16;
  if (name == "4:3") return 4.f / 3;
  if (name == "3:2") return 3.f / 2;
  if (name == "16:9") return 16.f / 9;
  if (name == "21:9") return 21.f / 9;
  if (name == "2.35:1") return 2.35f;
  return 0;
}

constexpr float kPhi = std::numbers::phi_v<float>;
constexpr float kQuarter = std::numbers::pi_v<float> / 2;

auto spiral_points(Frame frame, std::string_view direction) -> std::vector<Point> {
  // 每旋转 90 度半径缩小至 1/φ。竖幅先旋转，再按曲线包围盒等比缩放。
  const float w = frame.right - frame.left;
  const float h = frame.bottom - frame.top;
  std::vector<Point> points;
  Frame bounds{};
  for (int i = 0; i <= 16 * 64; ++i) {
    const float turns = i / 64.f;
    const float radius = std::pow(kPhi, -turns);
    const float angle = turns * kQuarter;
    const float x = -radius * std::cos(angle);
    const float y = radius * std::sin(angle);
    const Point p = w >= h ? Point{x, y} : Point{-y, -x};
    bounds.left = std::min(bounds.left, p.x);
    bounds.right = std::max(bounds.right, p.x);
    bounds.top = std::min(bounds.top, p.y);
    bounds.bottom = std::max(bounds.bottom, p.y);
    points.push_back(p);
  }
  const float scale = std::min(w / (bounds.right - bounds.left), h / (bounds.bottom - bounds.top));
  const float sx = direction.ends_with("Left") ? -scale : scale;
  const float sy = direction.starts_with("bottom") ? -scale : scale;
  for (auto& p : points) {
    p.x = frame.left + w / 2 + sx * (p.x - (bounds.left + bounds.right) / 2);
    p.y = frame.top + h / 2 + sy * (p.y - (bounds.top + bounds.bottom) / 2);
  }
  return points;
}

}  // namespace

auto calculate_layout(const Options& options, float width, float height) -> Layout {
  Layout layout{};
  const float ratio = aspect_ratio(options.frame_ratio);
  const float w = ratio > 0 ? std::min(width, height * ratio) : width;
  const float h = ratio > 0 ? std::min(height, width / ratio) : height;
  const float x = (width - w) / 2;
  const float y = (height - h) / 2;
  layout.frame = {x, y, x + w, y + h};

  // 所有参考线都以模拟裁剪后的画幅为基准。
  auto cross = [&](float t) {
    layout.lines.emplace_back(Point{x + w * t, y}, Point{x + w * t, y + h});
    layout.lines.emplace_back(Point{x, y + h * t}, Point{x + w, y + h * t});
  };
  if (options.thirds) {
    cross(1.f / 3);
    cross(2.f / 3);
  }
  if (options.center) cross(0.5f);
  if (options.golden_ratio) {
    cross(1 - 1 / kPhi);
    cross(1 / kPhi);
  }
  if (options.diagonals) {
    layout.lines.emplace_back(Point{x, y}, Point{x + w, y + h});
    layout.lines.emplace_back(Point{x + w, y}, Point{x, y + h});
  }
  if (options.golden_spiral) layout.spiral = spiral_points(layout.frame, options.spiral_direction);
  return layout;
}

}  // namespace features::composition_guides
