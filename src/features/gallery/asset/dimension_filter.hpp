#pragma once

#include "vendor/std.hpp"

#include "core/database/types.hpp"
#include "features/gallery/types.hpp"

namespace features::gallery::asset::dimension_filter {

struct DimensionClassification {
  std::string_view aspect_ratio;
  std::string_view resolution_tier;
};

// 输入是已知且为正数的宽高，与筛选 SQL 使用相同的预设和分界。
auto classify(std::int32_t width, std::int32_t height) -> DimensionClassification;

auto append_conditions(const QueryAssetsFilters& filters, std::vector<std::string>& conditions,
                       std::vector<core::database::DbParam>& params,
                       std::string_view asset_table_alias = "") -> std::expected<void, std::string>;

}  // namespace features::gallery::asset::dimension_filter
