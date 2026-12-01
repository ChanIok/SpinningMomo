#include "extensions/infinity_nikki/metadata_dict.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/rfl.hpp"

#include "core/http_client/http_client.hpp"
#include "core/http_client/types.hpp"
#include "core/state/app_state.hpp"
#include "extensions/infinity_nikki/types.hpp"
#include "utils/logger/logger.hpp"

namespace extensions::infinity_nikki::metadata_dict {

// 远端在线字典地址：不随客户端打包发布。
constexpr std::string_view kDictionaryUrl =
    "https://nuan5.pro/assets/data/spinning-momo-camera.json";
// 字典在内存中的有效期，过期后会尝试后台刷新。
constexpr auto kDictionaryTtl = std::chrono::hours(6);

struct MetadataItem {
  std::optional<std::string> icon;
  std::optional<std::string> zh;
  std::optional<std::string> en;
};

struct MetadataPayloadData {
  // 与远端 JSON 的 d 字段保持一致；只消费详情页会展示的元数据。
  std::optional<std::unordered_map<std::string, MetadataItem>> poses;
  std::optional<std::unordered_map<std::string, MetadataItem>> filters;
  std::optional<std::unordered_map<std::string, MetadataItem>> lights;
  // worlds 与其他分类不同，每项固定为 [中文名, 英文名]。
  std::optional<std::unordered_map<std::string, std::array<std::string, 2>>> worlds;
};

struct MetadataPayload {
  std::optional<std::string> v;
  std::optional<MetadataPayloadData> d;
};

struct MetadataDictionary {
  std::unordered_map<std::string, MetadataItem> poses;
  std::unordered_map<std::string, MetadataItem> filters;
  std::unordered_map<std::string, MetadataItem> lights;
  std::unordered_map<std::string, MetadataItem> worlds;
};

struct MetadataDictionaryCache {
  std::mutex mutex;
  std::optional<MetadataDictionary> cached_dictionary;
  std::chrono::steady_clock::time_point last_updated = std::chrono::steady_clock::time_point::min();
};

auto dictionary_cache() -> MetadataDictionaryCache& {
  // 进程级单例缓存：整个应用共享一份在线字典。
  static MetadataDictionaryCache cache;
  return cache;
}

auto is_cached_dictionary_fresh(const MetadataDictionaryCache& cache) -> bool {
  if (!cache.cached_dictionary.has_value()) {
    return false;
  }
  return (std::chrono::steady_clock::now() - cache.last_updated) < kDictionaryTtl;
}

auto resolve_name(const std::unordered_map<std::string, MetadataItem>& dictionary,
                  const std::optional<std::int64_t>& id, std::string_view locale_key)
    -> std::optional<std::string> {
  if (!id.has_value()) {
    return std::nullopt;
  }

  auto it = dictionary.find(std::to_string(*id));
  if (it == dictionary.end()) {
    return std::nullopt;
  }

  const auto& item = it->second;
  // 优先返回当前语言；若缺失则回退到另一语言，尽量避免空展示。
  if (locale_key == "zh") {
    if (item.zh.has_value() && !item.zh->empty()) return item.zh;
    if (item.en.has_value() && !item.en->empty()) return item.en;
    return std::nullopt;
  }

  if (item.en.has_value() && !item.en->empty()) return item.en;
  if (item.zh.has_value() && !item.zh->empty()) return item.zh;
  return std::nullopt;
}

auto to_locale_key(std::optional<std::string> locale) -> std::string_view {
  // 后端只需要区分中/英文两档，简化映射逻辑。
  if (locale.has_value() && locale->rfind("zh", 0) == 0) {
    return "zh";
  }
  return "en";
}

auto parse_dictionary_payload(const std::string& body)
    -> std::expected<MetadataDictionary, std::string> {
  auto parsed = rfl::json::read<MetadataPayload, rfl::DefaultIfMissing>(body);
  if (!parsed) {
    return std::unexpected("Failed to parse camera metadata dictionary: " + parsed.error().what());
  }
  if (!parsed->d.has_value()) {
    return std::unexpected("Failed to parse camera metadata dictionary: missing data field");
  }

  MetadataDictionary dictionary;
  auto data = std::move(parsed->d.value());
  // 使用空 map 兜底，保证下游 lookup 总是可执行。
  dictionary.poses =
      std::move(data.poses.value_or(std::unordered_map<std::string, MetadataItem>{}));
  dictionary.filters =
      std::move(data.filters.value_or(std::unordered_map<std::string, MetadataItem>{}));
  dictionary.lights =
      std::move(data.lights.value_or(std::unordered_map<std::string, MetadataItem>{}));
  if (data.worlds.has_value()) {
    for (auto& [id, names] : *data.worlds) {
      MetadataItem item;
      // 远端用 <.blank> 表示缺失译名，转换为空值以复用语言回退逻辑。
      if (!names[0].empty() && names[0] != "<.blank>") item.zh = std::move(names[0]);
      if (!names[1].empty() && names[1] != "<.blank>") item.en = std::move(names[1]);
      dictionary.worlds.emplace(id, std::move(item));
    }
  }
  return dictionary;
}

auto fetch_and_parse_dictionary(core::AppState& app_state)
    -> asio::awaitable<std::expected<MetadataDictionary, std::string>> {
  // 只读取公开 JSON，不带业务副作用。
  core::http_client::Request request{
      .method = "GET",
      .url = std::string(kDictionaryUrl),
      .headers = {core::http_client::Header{.name = "Accept", .value = "application/json"}},
  };

  auto response = co_await core::http_client::fetch(app_state, request);
  if (!response) {
    co_return std::unexpected("Failed to fetch camera metadata dictionary: " + response.error());
  }

  if (response->status_code < 200 || response->status_code >= 300) {
    // 非 2xx 统一视为失败，交给上层做缓存回退。
    co_return std::unexpected("Camera metadata dictionary returned non-2xx response: " +
                              std::to_string(response->status_code));
  }

  co_return parse_dictionary_payload(response->body);
}

auto load_dictionary(core::AppState& app_state)
    -> asio::awaitable<std::expected<MetadataDictionary, std::string>> {
  auto& cache = dictionary_cache();

  // 热路径：优先返回新鲜缓存，避免在详情面板频繁切换时反复请求远端字典。
  {
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (is_cached_dictionary_fresh(cache)) {
      co_return *cache.cached_dictionary;
    }
  }

  auto fetched = co_await fetch_and_parse_dictionary(app_state);
  if (!fetched) {
    std::lock_guard<std::mutex> lock(cache.mutex);
    // 网络失败时优先回退旧缓存，保证 UI 至少能继续显示上一次可用映射。
    if (cache.cached_dictionary.has_value()) {
      Logger().warn("Use stale Infinity Nikki metadata dictionary because refresh failed: {}",
                    fetched.error());
      co_return *cache.cached_dictionary;
    }
    co_return std::unexpected(fetched.error());
  }

  {
    std::lock_guard<std::mutex> lock(cache.mutex);
    // 刷新成功后原子替换缓存并更新时间戳。
    cache.cached_dictionary = fetched.value();
    cache.last_updated = std::chrono::steady_clock::now();
    co_return *cache.cached_dictionary;
  }
}

auto resolve_metadata_names(core::AppState& app_state,
                            const GetInfinityNikkiMetadataNamesParams& params)
    -> asio::awaitable<std::expected<InfinityNikkiMetadataNames, std::string>> {
  // 统一入口：先拿字典，再按传入 id + locale 做“最小响应”映射。
  auto dictionary = co_await load_dictionary(app_state);
  if (!dictionary) {
    co_return std::unexpected(dictionary.error());
  }

  auto locale_key = to_locale_key(params.locale);

  co_return InfinityNikkiMetadataNames{
      .filter_name = resolve_name(dictionary->filters, params.filter_id, locale_key),
      .pose_name = resolve_name(dictionary->poses, params.pose_id, locale_key),
      .light_name = resolve_name(dictionary->lights, params.light_id, locale_key),
      .other_pose_name = resolve_name(dictionary->poses, params.other_pose_id, locale_key),
      .world_name = resolve_name(dictionary->worlds, params.world_id, locale_key),
  };
}

}  // namespace extensions::infinity_nikki::metadata_dict
