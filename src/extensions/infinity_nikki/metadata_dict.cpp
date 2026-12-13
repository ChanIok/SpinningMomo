#include "extensions/infinity_nikki/metadata_dict.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/rfl.hpp"

#include "core/state/app_state.hpp"
#include "extensions/infinity_nikki/remote_data.hpp"
#include "extensions/infinity_nikki/types.hpp"

namespace extensions::infinity_nikki::metadata_dict {

// 远端在线字典地址：不随客户端打包发布。
constexpr std::string_view kDictionaryUrl =
    "https://nuan5.pro/assets/data/spinning-momo-camera.json";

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
  // worlds 按 [中文名, 英文名] 排列，尚无英文译名时可能只有中文名。
  std::optional<std::unordered_map<std::string, std::vector<std::string>>> worlds;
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
      if (!names.empty() && !names[0].empty() && names[0] != "<.blank>") {
        item.zh = std::move(names[0]);
      }
      if (names.size() >= 2 && !names[1].empty() && names[1] != "<.blank>") {
        item.en = std::move(names[1]);
      }
      dictionary.worlds.emplace(id, std::move(item));
    }
  }
  // 远端字段均可缺省，不能让空响应覆盖已有的有效字典。
  auto has_name = [](const auto& entry) {
    const auto& item = entry.second;
    return (item.zh && !item.zh->empty()) || (item.en && !item.en->empty());
  };
  if (!std::ranges::any_of(dictionary.poses, has_name) &&
      !std::ranges::any_of(dictionary.filters, has_name) &&
      !std::ranges::any_of(dictionary.lights, has_name) &&
      !std::ranges::any_of(dictionary.worlds, has_name)) {
    return std::unexpected("Camera metadata dictionary contains no names");
  }
  return dictionary;
}

auto to_locale_key(std::optional<std::string> locale) -> std::string_view {
  // 后端只需要区分中/英文两档，简化映射逻辑。
  if (locale.has_value() && locale->rfind("zh", 0) == 0) {
    return "zh";
  }
  return "en";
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

// 整个进程共用一份字典。详情页按 ID 和语言查询，只返回本张照片需要的名称。
auto resolve_metadata_names(core::AppState& app_state,
                            const GetInfinityNikkiMetadataNamesParams& params)
    -> asio::awaitable<std::expected<InfinityNikkiMetadataNames, std::string>> {
  static remote_data::Resource<MetadataDictionary> resource{
      .filename = "camera.json", .url = kDictionaryUrl, .parse = parse_dictionary_payload};
  auto result = co_await remote_data::ensure_loaded(app_state, resource);
  if (!result) {
    co_return std::unexpected(result.error());
  }

  auto locale_key = to_locale_key(params.locale);
  std::shared_lock lock(resource.mutex);
  const auto& dictionary = resource.data.value();

  co_return InfinityNikkiMetadataNames{
      .filter_name = resolve_name(dictionary.filters, params.filter_id, locale_key),
      .pose_name = resolve_name(dictionary.poses, params.pose_id, locale_key),
      .light_name = resolve_name(dictionary.lights, params.light_id, locale_key),
      .other_pose_name = resolve_name(dictionary.poses, params.other_pose_id, locale_key),
      .world_name = resolve_name(dictionary.worlds, params.world_id, locale_key),
  };
}

}  // namespace extensions::infinity_nikki::metadata_dict
