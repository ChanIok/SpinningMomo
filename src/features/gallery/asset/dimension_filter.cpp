#include "features/gallery/asset/dimension_filter.hpp"

#include "vendor/std.hpp"

namespace features::gallery::asset::dimension_filter {
namespace {

struct RatioPreset {
  std::string_view landscape_id;
  std::string_view portrait_id;
  double ratio;
};

// 从近方形到超宽排列；竖图用长短边比复用同一组边界。
constexpr std::array<RatioPreset, 8> kRatios = {{
    {"5:4", "4:5", 5.0 / 4.0},
    {"4:3", "3:4", 4.0 / 3.0},
    {"3:2", "2:3", 3.0 / 2.0},
    {"16:10", "10:16", 16.0 / 10.0},
    {"16:9", "9:16", 16.0 / 9.0},
    {"2:1", "1:2", 2.0},
    {"21:9", "9:21", 21.0 / 9.0},
    {"32:9", "9:32", 32.0 / 9.0},
}};

const auto kRatioBoundaries = [] {
  std::array<double, kRatios.size() - 1> boundaries{};
  for (std::size_t i = 0; i < boundaries.size(); ++i) {
    // 对数距离相等处是几何中点，无需在 SQL 中逐行计算对数。
    boundaries[i] = std::sqrt(kRatios[i].ratio * kRatios[i + 1].ratio);
  }
  return boundaries;
}();

struct ResolutionTier {
  std::string_view id;
  std::int64_t minimum;
  std::optional<std::int64_t> maximum;
};

constexpr std::array<ResolutionTier, 8> kResolutionTiers = {{
    {"below480p", 0, 480},
    {"480p", 480, 720},
    {"720p", 720, 1080},
    {"1080p", 1080, 1440},
    {"2k", 1440, 2160},
    {"4k", 2160, 4320},
    {"8k", 4320, 6480},
    {"12kPlus", 6480, std::nullopt},
}};

auto join_alternatives(const std::vector<std::string>& alternatives) -> std::string {
  std::string result;
  for (const auto& alternative : alternatives) {
    if (!result.empty()) result += " OR ";
    result += "(" + alternative + ")";
  }
  return "(" + result + ")";
}

}  // namespace

auto classify(std::int32_t width, std::int32_t height) -> DimensionClassification {
  const auto short_edge = std::min(width, height);
  const double ratio = static_cast<double>(std::max(width, height)) / short_edge;
  const auto index = static_cast<std::size_t>(std::ranges::lower_bound(kRatioBoundaries, ratio) -
                                              kRatioBoundaries.begin());
  const auto tier = std::ranges::find_if(kResolutionTiers, [&](const auto& item) {
    return short_edge >= item.minimum && (!item.maximum || short_edge < *item.maximum);
  });
  return {
      .aspect_ratio = width == height  ? "1:1"
                      : width > height ? kRatios[index].landscape_id
                                       : kRatios[index].portrait_id,
      .resolution_tier = tier->id,
  };
}

auto append_conditions(const QueryAssetsFilters& filters, std::vector<std::string>& conditions,
                       std::vector<core::database::DbParam>& params,
                       std::string_view asset_table_alias) -> std::expected<void, std::string> {
  const bool has_ratios = filters.aspect_ratios && !filters.aspect_ratios->empty();
  const bool has_resolutions = filters.resolution_tiers && !filters.resolution_tiers->empty();
  if (!has_ratios && !has_resolutions) return {};

  const auto prefix = asset_table_alias.empty() ? "" : std::string(asset_table_alias) + ".";
  const auto width = prefix + "width";
  const auto height = prefix + "height";
  conditions.push_back(std::format("{} > 0 AND {} > 0", width, height));

  if (has_ratios) {
    std::vector<std::string> alternatives;
    for (const auto& id : *filters.aspect_ratios) {
      if (id == "1:1") {
        alternatives.push_back(std::format("{} = {}", width, height));
        continue;
      }

      const auto preset = std::ranges::find_if(kRatios, [&](const auto& item) {
        return item.landscape_id == id || item.portrait_id == id;
      });
      if (preset == kRatios.end()) {
        return std::unexpected("Unknown aspect ratio: " + id);
      }
      const auto index = static_cast<std::size_t>(preset - kRatios.begin());
      const bool landscape = preset->landscape_id == id;
      const auto& long_edge = landscape ? width : height;
      const auto& short_edge = landscape ? height : width;
      auto condition = std::format("{} > {}", long_edge, short_edge);
      if (index > 0) {
        condition += std::format(" AND 1.0 * {} / {} > ?", long_edge, short_edge);
        params.push_back(kRatioBoundaries[index - 1]);
      }
      if (index < kRatioBoundaries.size()) {
        // 等距边界归入长短边比更小（更接近方形）的一组。
        condition += std::format(" AND 1.0 * {} / {} <= ?", long_edge, short_edge);
        params.push_back(kRatioBoundaries[index]);
      }
      alternatives.push_back(std::move(condition));
    }
    conditions.push_back(join_alternatives(alternatives));
  }

  if (has_resolutions) {
    const auto short_edge = std::format("MIN({}, {})", width, height);
    std::vector<std::string> alternatives;
    for (const auto& id : *filters.resolution_tiers) {
      const auto tier = std::ranges::find(kResolutionTiers, id, &ResolutionTier::id);
      if (tier == kResolutionTiers.end()) {
        return std::unexpected("Unknown resolution tier: " + id);
      }
      auto condition = std::format("{} >= ?", short_edge);
      params.push_back(tier->minimum);
      if (tier->maximum) {
        condition += std::format(" AND {} < ?", short_edge);
        params.push_back(*tier->maximum);
      }
      alternatives.push_back(std::move(condition));
    }
    conditions.push_back(join_alternatives(alternatives));
  }
  return {};
}

}  // namespace features::gallery::asset::dimension_filter
