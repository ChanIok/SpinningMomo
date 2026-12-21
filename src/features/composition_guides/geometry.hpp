#pragma once

#include "vendor/std.hpp"

#include "features/settings/types.hpp"

namespace features::composition_guides {

using Options = settings::CompositionGuidesSettings;

struct Point {
  float x, y;
};

struct Frame {
  float left, top, right, bottom;
};

struct Layout {
  Frame frame;
  std::vector<std::pair<Point, Point>> lines;
  std::vector<Point> spiral;
};

auto calculate_layout(const Options& options, float width, float height) -> Layout;

}  // namespace features::composition_guides
