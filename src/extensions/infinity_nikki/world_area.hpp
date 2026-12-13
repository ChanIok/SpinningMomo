#pragma once

#include "vendor/std.hpp"

#include "vendor/asio.hpp"

#include "core/state/app_state.hpp"
#include "extensions/infinity_nikki/types.hpp"

namespace extensions::infinity_nikki::world_area {

// 保留解码世界和用户记录两个来源，投影时再按优先级决定归属。
struct PhotoMapPointWithWorldRecord {
  std::int64_t asset_id;
  std::string name;
  std::optional<std::string> hash;
  std::optional<std::int64_t> file_created_at;
  double nikki_loc_x;
  double nikki_loc_y;
  std::optional<double> nikki_loc_z;
  std::optional<std::int64_t> world_id;
  std::optional<std::string> user_world_id;
};

// 内部匹配只使用主版本号；与官方地图交互时仍保留完整的 official_world_id。
auto normalize_world_id(std::string_view world_id) -> std::string;

// 为详情页返回自动判定和最终生效的世界。无法判定时返回空值，配置加载失败则返回错误。
auto resolve_map_area(core::AppState& app_state, const InfinityNikkiExtractedParams& extracted,
                      const InfinityNikkiUserRecord& user_record)
    -> asio::awaitable<std::expected<std::optional<InfinityNikkiMapArea>, std::string>>;

// 只保留属于请求世界的照片，并将游戏坐标转换为地图经纬度（lat/lng）。
auto project_photo_points(core::AppState& app_state, std::string_view requested_world_id,
                          const std::vector<PhotoMapPointWithWorldRecord>& points)
    -> asio::awaitable<std::expected<std::vector<PhotoMapPoint>, std::string>>;

// 首次使用优先读取本地配置，过期时后台更新。RPC 获取独立副本，不持有内部引用。
auto get_map_config(core::AppState& app_state)
    -> asio::awaitable<std::expected<InfinityNikkiMapConfig, std::string>>;

}  // namespace extensions::infinity_nikki::world_area
