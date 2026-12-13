#include "extensions/infinity_nikki/world_area.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/rfl.hpp"

#include "core/state/app_state.hpp"
#include "extensions/infinity_nikki/remote_data.hpp"
#include "extensions/infinity_nikki/types.hpp"

namespace extensions::infinity_nikki::world_area {

namespace {

// 各世界的区域多边形、坐标变换参数和官方 world_id 映射由远端配置提供，
// 客户端不再硬编码这些规则。
constexpr std::string_view kMapConfigUrl = "https://api.infinitymomo.com/api/v1/map.json";

// 游戏内原始坐标（来自照片 EXIF 提取）。
struct GamePoint {
  double x = 0.0;
  double y = 0.0;
  std::optional<double> z;
};

// 经过坐标变换后的地图经纬度，可直接用于 Leaflet 等地图引擎。
struct MapCoordinate {
  double lat = 0.0;
  double lng = 0.0;
};

// 自动判定和最终生效的世界可能不同。两个指针都只在配置读锁内有效。
struct ResolvedPhotoWorld {
  const InfinityNikkiMapWorld* auto_world = nullptr;
  const InfinityNikkiMapWorld* world = nullptr;
  std::optional<std::string> user_world_id;
};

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

// 标准化官方 world_id（保留版本号，只去除首尾空白和包裹双引号）。
// localStorage 等处可能存储带引号的值如 "\"1010202.1\""。
auto normalize_official_world_id(std::string_view world_id) -> std::string {
  auto normalized_world_id = trim_ascii_copy(world_id);
  if (normalized_world_id.size() >= 2 && normalized_world_id.front() == '"' &&
      normalized_world_id.back() == '"') {
    normalized_world_id = trim_ascii_copy(
        std::string_view(normalized_world_id).substr(1, normalized_world_id.size() - 2));
  }
  return normalized_world_id;
}

// 校验官方 world_id 格式：纯数字或 "数字.数字"（如 "1.1"、"10000001.1"）。
auto is_valid_official_world_id(std::string_view world_id) -> bool {
  if (world_id.empty()) {
    return false;
  }

  bool saw_dot = false;
  std::size_t digits_before_dot = 0;
  std::size_t digits_after_dot = 0;

  for (const auto ch : world_id) {
    if (ch == '.') {
      if (saw_dot) {
        return false;
      }
      saw_dot = true;
      continue;
    }

    if (!std::isdigit(static_cast<unsigned char>(ch))) {
      return false;
    }

    if (saw_dot) {
      ++digits_after_dot;
    } else {
      ++digits_before_dot;
    }
  }

  return digits_before_dot > 0 && (!saw_dot || digits_after_dot > 0);
}

// 校验单条区域规则：polygon 至少 3 个点、坐标有限、z_range 合法。
auto validate_rule(const InfinityNikkiMapWorldRule& rule, std::string_view world_id,
                   std::size_t rule_index) -> std::expected<void, std::string> {
  if (rule.polygon.size() < 3) {
    return std::unexpected(
        std::format("Map config world '{}' rule {} has fewer than 3 points", world_id, rule_index));
  }

  for (const auto& point : rule.polygon) {
    if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
      return std::unexpected(
          std::format("Map config world '{}' rule {} has invalid point", world_id, rule_index));
    }
  }

  if (rule.z_range.has_value()) {
    const auto& z_range = *rule.z_range;
    if (z_range.min.has_value() && !std::isfinite(*z_range.min)) {
      return std::unexpected(std::format("Map config world '{}' rule {} has invalid zRange.min",
                                         world_id, rule_index));
    }
    if (z_range.max.has_value() && !std::isfinite(*z_range.max)) {
      return std::unexpected(std::format("Map config world '{}' rule {} has invalid zRange.max",
                                         world_id, rule_index));
    }
    if (z_range.min.has_value() && z_range.max.has_value() && *z_range.min > *z_range.max) {
      return std::unexpected(
          std::format("Map config world '{}' rule {} has zRange.min greater than zRange.max",
                      world_id, rule_index));
    }
  }

  return {};
}

// 校验并标准化整个地图配置：检查 schema 版本、world_id 唯一性、
// default_world_id 有效性、坐标参数合法性，以及每条规则的 polygon/z_range。
auto validate_and_normalize_config(InfinityNikkiMapConfig config)
    -> std::expected<InfinityNikkiMapConfig, std::string> {
  if (config.schema_version != 1) {
    return std::unexpected("Unsupported Infinity Nikki map config schema version: " +
                           std::to_string(config.schema_version));
  }

  config.default_world_id = normalize_world_id(config.default_world_id);
  if (config.default_world_id.empty()) {
    return std::unexpected("Infinity Nikki map config default_world_id is empty");
  }

  if (config.worlds.empty()) {
    return std::unexpected("Infinity Nikki map config contains no worlds");
  }

  std::unordered_set<std::string> world_ids;
  bool found_default_world = false;

  for (auto& world : config.worlds) {
    world.world_id = normalize_world_id(world.world_id);
    world.official_world_id = normalize_official_world_id(world.official_world_id);

    if (world.world_id.empty()) {
      return std::unexpected("Infinity Nikki map config contains a world with empty world_id");
    }
    if (!is_valid_official_world_id(world.official_world_id)) {
      return std::unexpected("Infinity Nikki map config world '" + world.world_id +
                             "' has invalid official_world_id");
    }
    if (!world_ids.insert(world.world_id).second) {
      return std::unexpected("Infinity Nikki map config has duplicated world_id: " +
                             world.world_id);
    }
    const auto& coordinate = world.coordinate;
    if (!std::isfinite(coordinate.x_scale) || coordinate.x_scale == 0.0 ||
        !std::isfinite(coordinate.x_bias) || !std::isfinite(coordinate.y_scale) ||
        coordinate.y_scale == 0.0 || !std::isfinite(coordinate.y_bias)) {
      return std::unexpected("Infinity Nikki map config world '" + world.world_id +
                             "' has invalid coordinate profile");
    }

    if (world.world_id == config.default_world_id) {
      found_default_world = true;
    }

    for (std::size_t index = 0; index < world.rules.size(); ++index) {
      if (auto rule_result = validate_rule(world.rules[index], world.world_id, index);
          !rule_result) {
        return std::unexpected(rule_result.error());
      }
    }
  }

  if (!found_default_world) {
    return std::unexpected("Infinity Nikki map config default_world_id is not present in worlds");
  }

  return config;
}

// 本地文件和远端响应共用校验规则，避免不支持的版本或损坏的配置参与区域判定。
auto parse_map_config_payload(const std::string& body)
    -> std::expected<InfinityNikkiMapConfig, std::string> {
  auto parsed =
      rfl::json::read<InfinityNikkiMapConfig, rfl::SnakeCaseToCamelCase, rfl::DefaultIfMissing>(
          body);
  if (!parsed) {
    return std::unexpected("Failed to parse Infinity Nikki map config: " + parsed.error().what());
  }

  return validate_and_normalize_config(std::move(parsed.value()));
}

// 照片详情、地图点位和配置 RPC 共用一份进程级配置。
auto map_config_resource() -> remote_data::Resource<InfinityNikkiMapConfig>& {
  static remote_data::Resource<InfinityNikkiMapConfig> resource{
      .filename = "map.json", .url = kMapConfigUrl, .parse = parse_map_config_payload};
  return resource;
}

// 按标准化后的 world_id 精确查找；未收录时返回 nullptr，由调用方决定是否回退。
auto find_world(const InfinityNikkiMapConfig& config, std::string_view world_id)
    -> const InfinityNikkiMapWorld* {
  const auto normalized_world_id = normalize_world_id(world_id);
  if (normalized_world_id.empty()) {
    return nullptr;
  }

  for (const auto& world : config.worlds) {
    if (world.world_id == normalized_world_id) {
      return &world;
    }
  }

  return nullptr;
}

// 射线法（ray casting）判断点是否在多边形内部。
auto is_point_in_polygon(double x, double y,
                         const std::vector<InfinityNikkiMapPolygonPoint>& polygon) -> bool {
  if (polygon.size() < 3) {
    return false;
  }

  bool is_inside = false;
  for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
    const auto& current_point = polygon[i];
    const auto& previous_point = polygon[j];

    const auto yi = current_point.y;
    const auto xi = current_point.x;
    const auto yj = previous_point.y;
    const auto xj = previous_point.x;

    const bool intersects = (yi > y) != (yj > y) &&
                            x < ((xj - xi) * (y - yi)) / (yj - yi == 0.0 ? 1e-12 : (yj - yi)) + xi;
    if (intersects) {
      is_inside = !is_inside;
    }
  }

  return is_inside;
}

// 根据游戏坐标推断所属世界：依次遍历每个世界的规则，
// 先检查 z_range 再检查 polygon，首条命中即返回；
// 全部未命中则回退到 config.default_world_id。
auto resolve_world_or_default(const InfinityNikkiMapConfig& config, const GamePoint& point)
    -> const InfinityNikkiMapWorld* {
  for (const auto& world : config.worlds) {
    for (const auto& rule : world.rules) {
      if (rule.z_range.has_value()) {
        const auto& z_range = *rule.z_range;
        const bool has_min = z_range.min.has_value() && std::isfinite(*z_range.min);
        const bool has_max = z_range.max.has_value() && std::isfinite(*z_range.max);
        if ((has_min || has_max) && (!point.z.has_value() || !std::isfinite(*point.z))) {
          continue;
        }
        if (has_min && *point.z < *z_range.min) {
          continue;
        }
        if (has_max && *point.z > *z_range.max) {
          continue;
        }
      }

      if (is_point_in_polygon(point.x, point.y, rule.polygon)) {
        return &world;
      }
    }
  }

  return find_world(config, config.default_world_id);
}

// 照片自带的世界是事实；只有缺少它时，才使用用户修正或坐标推断。
// 未收录的解码世界不回退到其他世界，避免生成错误地图点。
auto resolve_photo_world(const InfinityNikkiMapConfig& map_config,
                         const std::optional<std::int64_t>& decoded_world_id,
                         const std::optional<std::string>& user_world_id,
                         const std::optional<GamePoint>& game_point) -> ResolvedPhotoWorld {
  if (decoded_world_id.has_value()) {
    const auto* world = find_world(map_config, std::to_string(*decoded_world_id));
    return ResolvedPhotoWorld{.auto_world = world, .world = world};
  }

  const auto* auto_world =
      game_point.has_value() ? resolve_world_or_default(map_config, *game_point) : nullptr;
  if (user_world_id.has_value()) {
    if (const auto* world = find_world(map_config, *user_world_id); world != nullptr) {
      return ResolvedPhotoWorld{
          .auto_world = auto_world, .world = world, .user_world_id = world->world_id};
    }
  }
  return ResolvedPhotoWorld{.auto_world = auto_world, .world = auto_world};
}

// 将游戏坐标通过线性变换转为地图经纬度。
// 官方地图的经纬度约定与游戏坐标轴向相反，所以 map_x → lng, map_y → lat。
auto transform_game_to_map_coordinates(const GamePoint& point, const InfinityNikkiMapWorld& world)
    -> std::expected<MapCoordinate, std::string> {
  const auto& profile = world.coordinate;
  const auto map_x = point.x * profile.x_scale + profile.x_bias;
  const auto map_y = point.y * profile.y_scale + profile.y_bias;
  if (!std::isfinite(map_x) || !std::isfinite(map_y)) {
    return std::unexpected("Map coordinate transform produced non-finite result");
  }

  return MapCoordinate{
      .lat = map_y,
      .lng = map_x,
  };
}

}  // namespace

// 将 world_id 标准化为纯数字主版本（去掉小数点及之后的部分，如 "10000001.1" → "10000001"）。
// 数据库和远端配置中的 world_id 可能带有版本号后缀，统一去掉以进行匹配。
auto normalize_world_id(std::string_view world_id) -> std::string {
  auto normalized_world_id = trim_ascii_copy(world_id);
  if (const auto dot_pos = normalized_world_id.find('.'); dot_pos != std::string::npos) {
    normalized_world_id = normalized_world_id.substr(0, dot_pos);
  }
  return normalized_world_id;
}

auto resolve_map_area(core::AppState& app_state, const InfinityNikkiExtractedParams& extracted,
                      const InfinityNikkiUserRecord& user_record)
    -> asio::awaitable<std::expected<std::optional<InfinityNikkiMapArea>, std::string>> {
  auto& resource = map_config_resource();
  auto loaded = co_await remote_data::ensure_loaded(app_state, resource);
  if (!loaded) {
    co_return std::unexpected(loaded.error());
  }

  std::optional<GamePoint> game_point;
  if (extracted.nikki_loc_x.has_value() && extracted.nikki_loc_y.has_value()) {
    game_point = GamePoint{
        .x = *extracted.nikki_loc_x,
        .y = *extracted.nikki_loc_y,
        .z = extracted.nikki_loc_z,
    };
  }
  std::shared_lock lock(resource.mutex);
  const auto resolved = resolve_photo_world(resource.data.value(), extracted.world_id,
                                            user_record.world_id, game_point);
  if (resolved.world == nullptr || resolved.auto_world == nullptr) {
    co_return std::optional<InfinityNikkiMapArea>{};
  }

  co_return std::optional{InfinityNikkiMapArea{
      .auto_world_id = resolved.auto_world->world_id,
      .auto_official_world_id = resolved.auto_world->official_world_id,
      .user_world_id = resolved.user_world_id,
      .world_id = resolved.world->world_id,
      .official_world_id = resolved.world->official_world_id,
  }};
}

auto project_photo_points(core::AppState& app_state, std::string_view requested_world_id,
                          const std::vector<PhotoMapPointWithWorldRecord>& points)
    -> asio::awaitable<std::expected<std::vector<PhotoMapPoint>, std::string>> {
  const auto world_id = normalize_world_id(requested_world_id);
  if (world_id.empty()) {
    co_return std::vector<PhotoMapPoint>{};
  }

  auto& resource = map_config_resource();
  auto loaded = co_await remote_data::ensure_loaded(app_state, resource);
  if (!loaded) {
    co_return std::unexpected(loaded.error());
  }

  // 一批点位使用同一版规则，所有世界指针都在读锁释放前用完。
  std::shared_lock lock(resource.mutex);
  const auto& map_config = resource.data.value();
  const auto* requested_world = find_world(map_config, world_id);
  if (requested_world == nullptr) {
    co_return std::vector<PhotoMapPoint>{};
  }

  std::vector<PhotoMapPoint> filtered_points;
  filtered_points.reserve(points.size());

  for (const auto& point : points) {
    const GamePoint game_point{
        .x = point.nikki_loc_x,
        .y = point.nikki_loc_y,
        .z = point.nikki_loc_z,
    };

    const auto resolved =
        resolve_photo_world(map_config, point.world_id, point.user_world_id, game_point);
    const auto* resolved_world = resolved.world;
    // 只保留属于请求世界的点位。
    if (resolved_world == nullptr || resolved_world->world_id != requested_world->world_id) {
      continue;
    }

    // 将游戏坐标变换为地图经纬度，前端可直接用于标记点位。
    const auto map_coordinate = transform_game_to_map_coordinates(game_point, *resolved_world);
    if (!map_coordinate) {
      co_return std::unexpected(map_coordinate.error());
    }

    filtered_points.push_back(PhotoMapPoint{
        .asset_id = point.asset_id,
        .name = point.name,
        .hash = point.hash,
        .file_created_at = point.file_created_at,
        .nikki_loc_x = point.nikki_loc_x,
        .nikki_loc_y = point.nikki_loc_y,
        .nikki_loc_z = point.nikki_loc_z,
        .lat = map_coordinate->lat,
        .lng = map_coordinate->lng,
        .world_id = resolved_world->world_id,
        .official_world_id = resolved_world->official_world_id,
    });
  }

  co_return filtered_points;
}

auto get_map_config(core::AppState& app_state)
    -> asio::awaitable<std::expected<InfinityNikkiMapConfig, std::string>> {
  auto& resource = map_config_resource();
  auto loaded = co_await remote_data::ensure_loaded(app_state, resource);
  if (!loaded) {
    co_return std::unexpected(loaded.error());
  }

  std::shared_lock lock(resource.mutex);
  co_return resource.data.value();
}

}  // namespace extensions::infinity_nikki::world_area
