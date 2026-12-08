#include "features/gallery/asset/service.hpp"

#include "vendor/std.hpp"

#include "core/database/database.hpp"
#include "core/database/types.hpp"
#include "core/state/app_state.hpp"
#include "features/gallery/asset/dimension_filter.hpp"
#include "features/gallery/asset/query_support.hpp"
#include "features/gallery/asset/repository.hpp"
#include "features/gallery/asset/thumbnail.hpp"
#include "features/gallery/color/repository.hpp"
#include "features/gallery/original_locator.hpp"
#include "features/gallery/types.hpp"
#include "utils/logger/logger.hpp"

namespace features::gallery::asset::service {

// ============= 内部辅助函数 =============

auto build_in_clause_placeholders(std::size_t count) -> std::string {
  if (count == 0) {
    return "";
  }

  std::string placeholders;
  placeholders.reserve(count * 2 - 1);
  for (std::size_t i = 0; i < count; ++i) {
    if (i > 0) {
      placeholders += ",";
    }
    placeholders += "?";
  }

  return placeholders;
}

auto normalize_asset_ids(const std::vector<std::int64_t>& asset_ids)
    -> std::pair<std::vector<std::int64_t>, std::int64_t> {
  std::vector<std::int64_t> normalized_asset_ids;
  normalized_asset_ids.reserve(asset_ids.size());
  std::unordered_set<std::int64_t> seen_asset_ids;
  std::int64_t invalid_count = 0;

  for (const auto asset_id : asset_ids) {
    if (asset_id <= 0) {
      ++invalid_count;
      continue;
    }

    if (seen_asset_ids.insert(asset_id).second) {
      normalized_asset_ids.push_back(asset_id);
    }
  }

  return {std::move(normalized_asset_ids), invalid_count};
}

auto is_valid_review_flag(const std::string& review_flag) -> bool {
  return review_flag == "none" || review_flag == "picked" || review_flag == "rejected";
}

auto trim_ascii_copy(std::string_view value) -> std::string {
  auto is_space = [](unsigned char ch) { return std::isspace(ch) != 0; };

  std::size_t start = 0;
  while (start < value.size() && is_space(static_cast<unsigned char>(value[start]))) {
    ++start;
  }

  std::size_t end = value.size();
  while (end > start && is_space(static_cast<unsigned char>(value[end - 1]))) {
    --end;
  }

  return std::string(value.substr(start, end - start));
}

// ============= 查询服务实现 =============

auto get_dimension_filter_options(core::AppState& app_state, const DimensionFilterScope& scope)
    -> std::expected<DimensionFilterOptions, std::string> {
  QueryAssetsFilters filters;
  filters.folder_id = scope.folder_id;
  filters.include_subfolders = scope.include_subfolders;
  filters.tag_ids = scope.tag_ids;
  filters.tag_match_mode = scope.tag_match_mode;
  auto where_result = query_support::build_unified_where_clause(filters);
  if (!where_result) return std::unexpected(where_result.error());
  const auto& [where_clause, params] = *where_result;

  struct Dimensions {
    std::int32_t width;
    std::int32_t height;
  };
  // 覆盖整个浏览范围，重复尺寸只需归类一次，不受分页或尺寸选择影响。
  auto dimensions = core::database::query<Dimensions>(
      app_state,
      std::format("SELECT DISTINCT width, height FROM assets {} AND width > 0 AND height > 0",
                  where_clause),
      params);
  if (!dimensions) return std::unexpected(dimensions.error());

  std::set<std::string> aspect_ratios;
  std::set<std::string> resolution_tiers;
  for (const auto& item : *dimensions) {
    const auto classified = dimension_filter::classify(item.width, item.height);
    aspect_ratios.emplace(classified.aspect_ratio);
    resolution_tiers.emplace(classified.resolution_tier);
  }
  return DimensionFilterOptions{
      .aspect_ratios = {aspect_ratios.begin(), aspect_ratios.end()},
      .resolution_tiers = {resolution_tiers.begin(), resolution_tiers.end()},
  };
}

// 统一的资产查询函数
auto query_assets(core::AppState& app_state, const QueryAssetsParams& params)
    -> std::expected<ListResponse, std::string> {
  // 1. 构建通用WHERE条件
  auto where_result = query_support::build_unified_where_clause(params.filters);
  if (!where_result) {
    return std::unexpected(where_result.error());
  }
  auto [where_clause, where_params] = std::move(where_result.value());

  // 2. 验证和构建 ORDER BY
  auto order_result =
      query_support::build_query_order_config(params.sort_by, params.sort_order, params.filters);
  if (!order_result) {
    return std::unexpected(order_result.error());
  }
  const auto& order_config = order_result.value();

  // 3. 获取总数（用于分页计算或前端显示）
  std::string count_sql = std::format("SELECT COUNT(*) FROM assets {}", where_clause);
  auto total_count_result = core::database::query_scalar<int>(app_state, count_sql, where_params);
  if (!total_count_result) {
    return std::unexpected("Failed to count assets: " + total_count_result.error());
  }
  int total_count = total_count_result->value_or(0);

  // 4. 构建主查询
  std::string sql = std::format(R"(
    SELECT id, name, path, type,
           (
             SELECT printf('#%02X%02X%02X', ac.r, ac.g, ac.b)
             FROM asset_colors ac
             WHERE ac.asset_id = assets.id
             ORDER BY ac.weight DESC, ac.id ASC
             LIMIT 1
           ) AS dominant_color_hex,
           rating, review_flag,
           description, width, height, size, extension, mime_type, hash,
           NULL AS root_id, NULL AS relative_path, folder_id,
           file_created_at, file_modified_at,
           created_at, updated_at
    FROM assets
    {}
    {}
  )",
                                where_clause, order_config.asset_order_clause);

  auto final_params = where_params;
  final_params.insert(final_params.end(), order_config.order_params.begin(),
                      order_config.order_params.end());

  // 5. 如果需要分页，添加 LIMIT/OFFSET
  int page = 1;
  int per_page = 500;
  bool has_pagination = params.page.has_value() && params.per_page.has_value();

  if (has_pagination) {
    page = params.page.value();
    per_page = params.per_page.value();
    int offset = (page - 1) * per_page;
    sql += " LIMIT ? OFFSET ?";
    final_params.push_back(per_page);
    final_params.push_back(offset);
  }

  // 6. 执行查询
  auto assets_result = core::database::query<Asset>(app_state, sql, final_params);
  if (!assets_result) {
    return std::unexpected("Failed to query assets: " + assets_result.error());
  }

  // 7. 构建响应
  ListResponse response;
  response.items = std::move(assets_result.value());

  auto locator_result =
      features::gallery::original_locator::populate_asset_locators(app_state, response.items);
  if (!locator_result) {
    return std::unexpected(locator_result.error());
  }

  response.total_count = total_count;

  if (has_pagination) {
    response.current_page = page;
    response.per_page = per_page;
    response.total_pages = (total_count + per_page - 1) / per_page;
  } else {
    // 不分页时，返回简单的分页信息
    response.current_page = 1;
    response.per_page = total_count;
    response.total_pages = 1;
  }

  if (params.active_asset_id.has_value()) {
    auto active_index_result = query_support::find_active_asset_index(
        app_state, params.filters, order_config, params.active_asset_id.value());
    if (!active_index_result) {
      return std::unexpected(active_index_result.error());
    }
    response.active_asset_index = active_index_result.value();
  }

  return response;
}

auto query_asset_layout_meta(core::AppState& app_state, const QueryAssetLayoutMetaParams& params)
    -> std::expected<QueryAssetLayoutMetaResponse, std::string> {
  auto where_result = query_support::build_unified_where_clause(params.filters);
  if (!where_result) {
    return std::unexpected(where_result.error());
  }
  auto [where_clause, where_params] = std::move(where_result.value());

  auto order_result =
      query_support::build_query_order_config(params.sort_by, params.sort_order, params.filters);
  if (!order_result) {
    return std::unexpected(order_result.error());
  }
  const auto& order_config = order_result.value();

  std::string sql = std::format(R"(
    SELECT id, type, width, height, hash,
           (
             SELECT printf('#%02X%02X%02X', ac.r, ac.g, ac.b)
             FROM asset_colors ac
             WHERE ac.asset_id = assets.id
             ORDER BY ac.weight DESC, ac.id ASC
             LIMIT 1
           ) AS dominant_color_hex,
           rating, review_flag
    FROM assets
    {}
    {}
  )",
                                where_clause, order_config.asset_order_clause);

  where_params.insert(where_params.end(), order_config.order_params.begin(),
                      order_config.order_params.end());
  auto items_result = core::database::query<AssetLayoutMetaItem>(app_state, sql, where_params);
  if (!items_result) {
    return std::unexpected("Failed to query asset layout meta: " + items_result.error());
  }

  QueryAssetLayoutMetaResponse response;
  response.items = std::move(items_result.value());
  response.total_count = static_cast<std::int32_t>(response.items.size());
  return response;
}

auto get_timeline_buckets(core::AppState& app_state, const TimelineBucketsParams& params)
    -> std::expected<TimelineBucketsResponse, std::string> {
  // 将 TimelineBucketsParams 转换为 QueryAssetsFilters，复用统一的过滤逻辑
  QueryAssetsFilters filters;
  filters.folder_id = params.folder_id;
  filters.include_subfolders = params.include_subfolders;
  filters.created_at_from = params.created_at_from;
  filters.created_at_to = params.created_at_to;
  filters.type = params.type;
  filters.aspect_ratios = params.aspect_ratios;
  filters.resolution_tiers = params.resolution_tiers;
  filters.search = params.search;
  filters.ratings = params.ratings;
  filters.review_flag = params.review_flag;
  filters.tag_ids = params.tag_ids;
  filters.tag_match_mode = params.tag_match_mode;
  filters.color_hexes = params.color_hexes;
  filters.color_match_mode = params.color_match_mode;
  filters.color_distance = params.color_distance;

  auto order_result = query_support::build_query_order_config(
      std::optional<std::string>{"created_at"}, params.sort_order, filters);
  if (!order_result) {
    return std::unexpected(order_result.error());
  }
  const auto& order_config = order_result.value();

  // 复用统一的 WHERE 条件构建器
  auto where_result = query_support::build_unified_where_clause(filters);
  if (!where_result) {
    return std::unexpected(where_result.error());
  }
  auto [where_clause, query_params] = std::move(where_result.value());

  // 按本地日历日聚合，分组使用与创建时间排序相同的有效时间表达式。
  std::string sql = std::format(R"(
    SELECT 
      strftime('%Y-%m-%d',
               datetime(COALESCE(file_created_at, created_at) / 1000, 'unixepoch', 'localtime'))
        AS date,
      strftime('%Y-%m',
               datetime(COALESCE(file_created_at, created_at) / 1000, 'unixepoch', 'localtime'))
        AS month,
      COUNT(*) as count
    FROM assets 
    {}
    GROUP BY date, month
    ORDER BY date {}
  )",
                                where_clause, order_config.sort_order);

  auto result = core::database::query<TimelineBucket>(app_state, sql, query_params);

  if (!result) {
    return std::unexpected("Failed to query timeline buckets: " + result.error());
  }

  // 计算总数
  int total_count = 0;
  for (const auto& bucket : result.value()) {
    total_count += bucket.count;
  }

  TimelineBucketsResponse response;
  response.buckets = std::move(result.value());
  response.total_count = total_count;

  if (params.active_asset_id.has_value()) {
    auto active_index_result = query_support::find_active_asset_index(
        app_state, filters, order_config, params.active_asset_id.value());
    if (!active_index_result) {
      return std::unexpected(active_index_result.error());
    }
    response.active_asset_index = active_index_result.value();
  }

  return response;
}

auto get_assets_by_month(core::AppState& app_state, const GetAssetsByMonthParams& params)
    -> std::expected<GetAssetsByMonthResponse, std::string> {
  // 验证月份格式
  if (!query_support::validate_month_format(params.month)) {
    return std::unexpected("Invalid month format. Expected: YYYY-MM");
  }

  // 转换为统一查询参数
  QueryAssetsParams query_params;
  query_params.filters.folder_id = params.folder_id;
  query_params.filters.include_subfolders = params.include_subfolders;
  query_params.filters.month = params.month;  // 关键：月份变成筛选条件
  query_params.filters.created_at_from = params.created_at_from;
  query_params.filters.created_at_to = params.created_at_to;
  query_params.filters.type = params.type;
  query_params.filters.aspect_ratios = params.aspect_ratios;
  query_params.filters.resolution_tiers = params.resolution_tiers;
  query_params.filters.search = params.search;
  query_params.filters.ratings = params.ratings;
  query_params.filters.review_flag = params.review_flag;
  query_params.filters.tag_ids = params.tag_ids;
  query_params.filters.tag_match_mode = params.tag_match_mode;
  query_params.filters.color_hexes = params.color_hexes;
  query_params.filters.color_match_mode = params.color_match_mode;
  query_params.filters.color_distance = params.color_distance;
  query_params.sort_by = "created_at";
  query_params.sort_order = params.sort_order;
  // 注意：不传 page，所以返回该月全部数据

  // 调用统一查询接口
  auto result = query_assets(app_state, query_params);
  if (!result) {
    return std::unexpected(result.error());
  }

  // 转换为 GetAssetsByMonthResponse 格式
  GetAssetsByMonthResponse response;
  response.month = params.month;
  response.assets = std::move(result.value().items);
  response.count = static_cast<int>(response.assets.size());

  return response;
}

auto get_asset_main_colors(core::AppState& app_state, const GetAssetMainColorsParams& params)
    -> std::expected<std::vector<AssetMainColor>, std::string> {
  auto result =
      features::gallery::color::repository::get_asset_main_colors(app_state, params.asset_id);
  if (!result) {
    return std::unexpected(result.error());
  }

  return result.value();
}

auto get_home_stats(core::AppState& app_state) -> std::expected<HomeStats, std::string> {
  std::string sql = R"(
    SELECT
      COUNT(*) AS total_count,
      COALESCE(SUM(CASE WHEN type = 'photo' THEN 1 ELSE 0 END), 0) AS photo_count,
      COALESCE(SUM(CASE WHEN type = 'video' THEN 1 ELSE 0 END), 0) AS video_count,
      COALESCE(SUM(CASE WHEN type = 'live_photo' THEN 1 ELSE 0 END), 0) AS live_photo_count,
      COALESCE(SUM(CASE WHEN size IS NOT NULL AND size > 0 THEN size ELSE 0 END), 0) AS total_size,
      COALESCE(
        SUM(
          CASE
            WHEN date(datetime(COALESCE(file_created_at, created_at) / 1000, 'unixepoch', 'localtime')) =
                 date('now', 'localtime') THEN 1
            ELSE 0
          END
        ),
        0
      ) AS today_added_count
    FROM assets
    WHERE missing_at IS NULL
  )";

  auto result = core::database::query_single<HomeStats>(app_state, sql);
  if (!result) {
    return std::unexpected("Failed to query home stats: " + result.error());
  }

  return result.value().value_or(HomeStats{});
}

auto get_batch_selection_summary(core::AppState& app_state,
                                 const BatchSelectionSummaryParams& params)
    -> std::expected<BatchSelectionSummary, std::string> {
  auto [normalized_asset_ids, invalid_count] = normalize_asset_ids(params.asset_ids);

  BatchSelectionSummary summary{
      .selected_count = static_cast<std::int64_t>(normalized_asset_ids.size()),
      .rating = std::nullopt,
      .rejected_state = std::nullopt,
      .description = std::nullopt,
      .common_tags = {},
  };

  if (invalid_count > 0 || normalized_asset_ids.empty()) {
    return summary;
  }

  const auto placeholders = build_in_clause_placeholders(normalized_asset_ids.size());

  struct BatchReviewAggregate {
    std::int64_t matched_count = 0;
    std::int64_t distinct_ratings = 0;
    std::optional<int> min_rating;
    std::int64_t rejected_count = 0;
    std::int64_t distinct_descriptions = 0;
    std::optional<std::string> common_description;
  };

  const auto aggregate_sql = std::format(R"(
    SELECT
      COUNT(*) AS matched_count,
      COUNT(DISTINCT rating) AS distinct_ratings,
      MIN(rating) AS min_rating,
      COALESCE(SUM(CASE WHEN review_flag = 'rejected' THEN 1 ELSE 0 END), 0) AS rejected_count,
      COUNT(DISTINCT COALESCE(description, '')) AS distinct_descriptions,
      MIN(COALESCE(description, '')) AS common_description
    FROM assets
    WHERE id IN ({}) AND missing_at IS NULL
  )",
                                         placeholders);

  std::vector<core::database::DbParam> aggregate_params;
  aggregate_params.reserve(normalized_asset_ids.size());
  for (const auto asset_id : normalized_asset_ids) {
    aggregate_params.push_back(asset_id);
  }

  auto aggregate_result = core::database::query_single<BatchReviewAggregate>(
      app_state, aggregate_sql, aggregate_params);
  if (!aggregate_result) {
    return std::unexpected("Failed to query batch selection summary: " + aggregate_result.error());
  }

  const auto aggregate = aggregate_result->value_or(BatchReviewAggregate{});
  // 摘要必须严格对应“当前真实选择集”；
  // 只要有 id 非法、缺失或不在库里，就回退到中性态，避免前端把部分结果误当成全量摘要。
  if (aggregate.matched_count != static_cast<std::int64_t>(normalized_asset_ids.size())) {
    return summary;
  }

  if (aggregate.distinct_ratings == 1) {
    summary.rating = aggregate.min_rating.value_or(0);
  }

  if (aggregate.rejected_count == aggregate.matched_count) {
    summary.rejected_state = true;
  } else if (aggregate.rejected_count == 0) {
    summary.rejected_state = false;
  }

  if (aggregate.distinct_descriptions == 1) {
    summary.description = aggregate.common_description.value_or("");
  }

  const auto common_tags_sql = std::format(R"(
    SELECT
      t.id,
      t.name,
      t.parent_id,
      t.sort_order,
      t.created_at,
      t.updated_at
    FROM tags t
    INNER JOIN asset_tags at ON t.id = at.tag_id
    WHERE at.asset_id IN ({})
    GROUP BY t.id, t.name, t.parent_id, t.sort_order, t.created_at, t.updated_at
    HAVING COUNT(DISTINCT at.asset_id) = ?
    ORDER BY t.sort_order, t.name
  )",
                                           placeholders);

  std::vector<core::database::DbParam> tag_params = aggregate_params;
  tag_params.push_back(aggregate.matched_count);

  auto common_tags_result = core::database::query<Tag>(app_state, common_tags_sql, tag_params);
  if (!common_tags_result) {
    return std::unexpected("Failed to query common tags for batch selection: " +
                           common_tags_result.error());
  }

  // 批量标签区只显示交集，不显示并集或部分命中的标签。
  summary.common_tags = std::move(common_tags_result.value());
  return summary;
}

auto update_assets_review_state(core::AppState& app_state,
                                const UpdateAssetsReviewStateParams& params)
    -> std::expected<OperationResult, std::string> {
  if (params.asset_ids.empty()) {
    return std::unexpected("No assets selected for review update");
  }

  if (!params.rating.has_value() && !params.review_flag.has_value()) {
    return std::unexpected("At least one review field must be provided");
  }

  if (params.rating.has_value() && (params.rating.value() < 0 || params.rating.value() > 5)) {
    return std::unexpected("Rating must be between 0 and 5");
  }

  if (params.review_flag.has_value() && !is_valid_review_flag(params.review_flag.value())) {
    return std::unexpected("Review flag must be one of none, picked, rejected");
  }

  std::vector<std::string> set_clauses;
  std::vector<core::database::DbParam> db_params;

  // 这里使用统一的批量更新入口，后续如果想扩展标记时间、操作者等元数据，只需在这里继续扩展。
  if (params.rating.has_value()) {
    set_clauses.push_back("rating = ?");
    db_params.push_back(static_cast<std::int64_t>(params.rating.value()));
  }

  if (params.review_flag.has_value()) {
    set_clauses.push_back("review_flag = ?");
    db_params.push_back(params.review_flag.value());
  }

  auto placeholders = build_in_clause_placeholders(params.asset_ids.size());
  std::string sql =
      std::format("UPDATE assets SET {} WHERE id IN ({})",
                  std::ranges::fold_left(set_clauses, std::string{},
                                         [](const std::string& acc, const std::string& clause) {
                                           return acc.empty() ? clause : acc + ", " + clause;
                                         }),
                  placeholders);

  for (const auto asset_id : params.asset_ids) {
    db_params.push_back(asset_id);
  }

  auto result = core::database::execute(app_state, sql, db_params);
  if (!result) {
    return std::unexpected("Failed to update assets review state: " + result.error());
  }

  return OperationResult{.success = true,
                         .message = "Assets review state updated successfully",
                         .affected_count = static_cast<std::int64_t>(params.asset_ids.size())};
}

auto update_asset_description(core::AppState& app_state, const UpdateAssetDescriptionParams& params)
    -> std::expected<OperationResult, std::string> {
  if (params.asset_id <= 0) {
    return std::unexpected("Asset id must be greater than 0");
  }

  auto asset_result =
      features::gallery::asset::repository::get_asset_by_id(app_state, params.asset_id);
  if (!asset_result) {
    return std::unexpected("Failed to load asset before updating description: " +
                           asset_result.error());
  }

  if (!asset_result->has_value()) {
    return std::unexpected("Asset not found");
  }

  auto normalized_description =
      params.description.has_value()
          ? std::optional<std::string>{trim_ascii_copy(params.description.value())}
          : std::nullopt;
  if (normalized_description.has_value() && normalized_description->empty()) {
    normalized_description = std::nullopt;
  }

  std::vector<core::database::DbParam> db_params;
  db_params.push_back(normalized_description.has_value()
                          ? core::database::DbParam{normalized_description.value()}
                          : core::database::DbParam{std::monostate{}});
  db_params.push_back(params.asset_id);

  auto result = core::database::query_scalar<std::int64_t>(
      app_state, "UPDATE assets SET description = ? WHERE id = ? RETURNING id", db_params);
  if (!result) {
    return std::unexpected("Failed to update asset description: " + result.error());
  }

  return OperationResult{.success = true,
                         .message = "Asset description updated successfully",
                         .affected_count = result->has_value() ? 1 : 0};
}

auto update_assets_description(core::AppState& app_state,
                               const UpdateAssetsDescriptionParams& params)
    -> std::expected<OperationResult, std::string> {
  auto [normalized_asset_ids, invalid_count] = normalize_asset_ids(params.asset_ids);

  if (normalized_asset_ids.empty()) {
    return OperationResult{
        .success = true,
        .message = "No valid assets to update description",
        .affected_count = 0,
        .failed_count =
            invalid_count > 0 ? std::optional<std::int64_t>{invalid_count} : std::nullopt,
    };
  }

  auto normalized_description =
      params.description.has_value()
          ? std::optional<std::string>{trim_ascii_copy(params.description.value())}
          : std::nullopt;
  if (normalized_description.has_value() && normalized_description->empty()) {
    normalized_description = std::nullopt;
  }

  const auto placeholders = build_in_clause_placeholders(normalized_asset_ids.size());
  const auto sql =
      std::format("UPDATE assets SET description = ? WHERE id IN ({}) RETURNING id", placeholders);

  std::vector<core::database::DbParam> db_params;
  db_params.reserve(normalized_asset_ids.size() + 1);
  db_params.push_back(normalized_description.has_value()
                          ? core::database::DbParam{normalized_description.value()}
                          : core::database::DbParam{std::monostate{}});
  for (const auto asset_id : normalized_asset_ids) {
    db_params.push_back(asset_id);
  }

  struct UpdatedAssetId {
    std::int64_t id = 0;
  };

  auto result = core::database::query<UpdatedAssetId>(app_state, sql, db_params);
  if (!result) {
    return std::unexpected("Failed to update assets description: " + result.error());
  }

  return OperationResult{
      .success = true,
      .message = "Assets description updated successfully",
      .affected_count = static_cast<std::int64_t>(result->size()),
      .failed_count = invalid_count > 0 ? std::optional<std::int64_t>{invalid_count} : std::nullopt,
      .unchanged_count = static_cast<std::int64_t>(normalized_asset_ids.size()) -
                         static_cast<std::int64_t>(result->size()),
  };
}

// ============= 维护服务实现 =============

auto get_missing_assets(core::AppState& app_state)
    -> std::expected<MissingAssetsResponse, std::string> {
  struct MissingAssetRow {
    std::int64_t id = 0;
    std::string name;
    std::string path;
    std::optional<std::string> hash;
    std::int64_t missing_at = 0;
  };

  auto items_result = core::database::query<MissingAssetRow>(app_state,
                                                             R"(
        SELECT id, name, path, hash, missing_at
        FROM assets
        WHERE missing_at IS NOT NULL
        ORDER BY path COLLATE NOCASE
      )");
  if (!items_result) {
    return std::unexpected("Failed to query missing assets: " + items_result.error());
  }

  struct HashRow {
    std::string hash;
  };

  auto hashes_result = core::database::query<HashRow>(app_state,
                                                      R"(
        SELECT DISTINCT candidate.hash
        FROM assets candidate
        WHERE candidate.missing_at IS NOT NULL
          AND candidate.hash IS NOT NULL
          AND candidate.hash != ''
          AND NOT EXISTS (
            SELECT 1
            FROM assets remaining
            WHERE remaining.hash = candidate.hash
              AND remaining.missing_at IS NULL
          )
      )");
  if (!hashes_result) {
    return std::unexpected("Failed to query reclaimable missing asset hashes: " +
                           hashes_result.error());
  }

  std::unordered_set<std::string> reclaimable_hashes;
  reclaimable_hashes.reserve(hashes_result->size());
  for (const auto& row : hashes_result.value()) {
    reclaimable_hashes.insert(row.hash);
  }

  auto storage_result = asset::thumbnail::measure_thumbnail_storage(app_state, reclaimable_hashes);
  if (!storage_result) {
    return std::unexpected("Failed to measure reclaimable thumbnails: " + storage_result.error());
  }

  MissingAssetsResponse response;
  response.items.reserve(items_result->size());
  for (auto& row : items_result.value()) {
    response.items.push_back(MissingAssetItem{
        .id = row.id,
        .name = std::move(row.name),
        .path = std::move(row.path),
        .hash = std::move(row.hash),
        .missing_at = row.missing_at,
    });
  }
  response.total_count = static_cast<std::int64_t>(response.items.size());
  response.reclaimable_thumbnail_count = storage_result->file_count;
  response.reclaimable_thumbnail_bytes = storage_result->total_size;
  return response;
}

auto purge_missing_assets(core::AppState& app_state, const PurgeMissingAssetsParams& params)
    -> std::expected<PurgeMissingAssetsResult, std::string> {
  std::vector<std::int64_t> requested_ids;
  if (params.ids.has_value()) {
    std::unordered_set<std::int64_t> unique_ids;
    for (const auto id : params.ids.value()) {
      if (id > 0) {
        unique_ids.insert(id);
      }
    }
    requested_ids.assign(unique_ids.begin(), unique_ids.end());
  }

  if (params.ids.has_value() && requested_ids.empty()) {
    return PurgeMissingAssetsResult{
        .success = true,
        .message = "No missing assets selected",
    };
  }

  struct DeletedMissingAssetRow {
    std::int64_t id = 0;
    std::optional<std::string> hash;
  };

  auto deleted_result = core::database::execute_transaction(
      app_state,
      [&](core::AppState& txn_app_state)
          -> std::expected<std::vector<DeletedMissingAssetRow>, std::string> {
        if (!params.ids.has_value()) {
          return core::database::query<DeletedMissingAssetRow>(
              txn_app_state, "DELETE FROM assets WHERE missing_at IS NOT NULL RETURNING id, hash");
        }

        const auto placeholders = build_in_clause_placeholders(requested_ids.size());
        std::vector<core::database::DbParam> db_params;
        db_params.reserve(requested_ids.size());
        for (const auto id : requested_ids) {
          db_params.push_back(id);
        }

        return core::database::query<DeletedMissingAssetRow>(
            txn_app_state,
            std::format(
                "DELETE FROM assets WHERE missing_at IS NOT NULL AND id IN ({}) RETURNING id, hash",
                placeholders),
            db_params);
      });
  if (!deleted_result) {
    return std::unexpected("Failed to purge missing assets: " + deleted_result.error());
  }

  std::unordered_set<std::string> deleted_hashes;
  for (const auto& row : deleted_result.value()) {
    if (row.hash.has_value() && !row.hash->empty()) {
      deleted_hashes.insert(row.hash.value());
    }
  }

  std::unordered_set<std::string> orphaned_hashes;
  for (const auto& hash : deleted_hashes) {
    auto count_result = core::database::query_scalar<std::int64_t>(
        app_state, "SELECT COUNT(*) FROM assets WHERE hash = ?", {hash});
    if (!count_result) {
      return std::unexpected("Failed to check thumbnail references after missing asset purge: " +
                             count_result.error());
    }
    if (count_result->value_or(0) == 0) {
      orphaned_hashes.insert(hash);
    }
  }

  auto thumbnail_result = asset::thumbnail::remove_thumbnail_files(app_state, orphaned_hashes);
  if (!thumbnail_result) {
    return std::unexpected("Missing assets were deleted, but thumbnail cleanup failed: " +
                           thumbnail_result.error());
  }

  const auto deleted_count = static_cast<std::int64_t>(deleted_result->size());
  const auto skipped_count =
      params.ids.has_value() ? static_cast<std::int64_t>(requested_ids.size()) - deleted_count : 0;
  return PurgeMissingAssetsResult{
      .success = thumbnail_result->failed_count == 0,
      .message = std::format("Purged {} missing asset(s)", deleted_count),
      .deleted_asset_count = deleted_count,
      .skipped_asset_count = skipped_count,
      .deleted_thumbnail_count = thumbnail_result->file_count,
      .released_thumbnail_bytes = thumbnail_result->total_size,
      .failed_thumbnail_count = thumbnail_result->failed_count,
  };
}

struct AssetCacheRow {
  std::int64_t id;
  std::string path;
  std::optional<std::int64_t> size;
  std::optional<std::int64_t> file_modified_at;
  std::optional<std::string> hash;
  std::optional<std::int64_t> missing_at;
};

// 把数据库缓存行转换成扫描阶段按路径查找的轻量元数据映射。
auto build_asset_cache(std::vector<AssetCacheRow> assets)
    -> std::unordered_map<std::string, Metadata> {
  std::unordered_map<std::string, Metadata> cache;
  cache.reserve(assets.size());
  for (auto& asset : assets) {
    auto path = asset.path;
    cache.emplace(path, Metadata{
                            .id = asset.id,
                            .path = std::move(asset.path),
                            .size = asset.size.value_or(0),
                            .file_modified_at = asset.file_modified_at.value_or(0),
                            .hash = asset.hash.value_or(""),
                            .missing_at = asset.missing_at,
                        });
  }
  return cache;
}

// 加载全库资产缓存，供确实需要跨扫描根对账的维护流程使用。
auto load_asset_cache(core::AppState& app_state)
    -> std::expected<std::unordered_map<std::string, Metadata>, std::string> {
  std::string sql = R"(
    SELECT id, path, size, file_modified_at, hash, missing_at
    FROM assets
  )";

  auto result = core::database::query<AssetCacheRow>(app_state, sql);
  if (!result) {
    return std::unexpected("Failed to load asset cache: " + result.error());
  }

  auto cache = build_asset_cache(std::move(result.value()));
  Logger().info("Loaded {} assets into memory cache", cache.size());
  return cache;
}

// 只加载指定扫描根下的资产缓存，供全量扫描在局部库存上完成分析与清理。
auto load_asset_cache_under_root(core::AppState& app_state, const std::string& root_path)
    -> std::expected<std::unordered_map<std::string, Metadata>, std::string> {
  auto descendant_begin = root_path;
  if (!descendant_begin.ends_with('/')) {
    descendant_begin.push_back('/');
  }
  // 内部路径统一使用正斜杠；把末尾 '/' 推进为 '0'，形成可走 path 索引的精确前缀区间。
  auto descendant_end = descendant_begin;
  descendant_end.back() = static_cast<char>(descendant_end.back() + 1);

  auto result = core::database::query<AssetCacheRow>(app_state,
                                                     R"(
        SELECT id, path, size, file_modified_at, hash, missing_at
        FROM assets
        WHERE path >= ? AND path < ?
      )",
                                                     {descendant_begin, descendant_end});
  if (!result) {
    return std::unexpected("Failed to load asset cache under root: " + result.error());
  }

  auto cache = build_asset_cache(std::move(result.value()));
  Logger().info("Loaded {} assets under '{}' into scan cache", cache.size(), root_path);
  return cache;
}

}  // namespace features::gallery::asset::service
