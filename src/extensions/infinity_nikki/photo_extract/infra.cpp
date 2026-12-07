#include "extensions/infinity_nikki/photo_extract/infra.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/rfl.hpp"

#include "core/database/database.hpp"
#include "core/database/types.hpp"
#include "core/http_client/http_client.hpp"
#include "core/http_client/types.hpp"
#include "core/state/app_state.hpp"
#include "extensions/infinity_nikki/photo_extract/codec.hpp"
#include "extensions/infinity_nikki/photo_extract/scan.hpp"
#include "extensions/infinity_nikki/types.hpp"
#include "features/gallery/folder/repository.hpp"

namespace extensions::infinity_nikki::photo_extract::infra {

struct DecodePhoto3ErrorField {
  std::optional<std::string> error;
};

struct Nuan5Light {
  std::optional<std::int64_t> l;
  std::optional<double> s;
};

struct Nuan5RawTime {
  std::optional<std::int64_t> d;
  std::optional<std::int64_t> h;
  std::optional<std::int64_t> m;
  std::optional<double> s;
};

struct Nuan5RawPos {
  std::optional<double> x;
  std::optional<double> y;
  std::optional<double> z;
};

struct Nuan5RawData {
  std::optional<Nuan5RawTime> time;
  std::optional<Nuan5RawPos> pos;
};

struct Nuan5Filter {
  std::optional<std::int64_t> f;
  std::optional<double> s;
};

struct Nuan5DiyEntry {
  std::optional<std::int64_t> i;
  std::optional<std::string> t;
  std::optional<std::int64_t> grid;
  std::optional<std::string> hex;
  std::optional<std::int64_t> p;
  std::optional<double> density;
  std::optional<bool> bg_color;
  std::optional<double> offset;
};

struct Nuan5World {
  std::int64_t id;
  std::optional<std::string> name;
};

struct Nuan5DecodedPhoto {
  std::optional<double> focal;
  std::optional<double> apeture;
  std::optional<double> rotation;
  std::optional<double> vignette;
  std::optional<Nuan5Filter> filter;
  std::optional<std::int64_t> pose;
  std::optional<Nuan5Light> light;
  std::optional<bool> hide_nikki;
  std::optional<std::string> camera_params;
  std::optional<bool> vertical;
  std::optional<double> bloomIntensity;
  std::optional<double> bloomThreshold;
  std::optional<double> brightness;
  std::optional<double> exposure;
  std::optional<double> contrast;
  std::optional<double> saturation;
  std::optional<double> vibrance;
  std::optional<double> highlights;
  std::optional<double> shadow;
  std::optional<std::vector<std::int64_t>> clothes;
  std::optional<std::map<std::string, std::vector<Nuan5DiyEntry>>> diy;
  std::optional<Nuan5RawData> raw;
  std::optional<Nuan5World> world;
  std::optional<std::int64_t> photo_mode;
  std::optional<InfinityNikkiMultiplayer> multiplayer;
};

constexpr std::string_view kExtractApiUrl = "https://nuan5.pro/api/decode-photo3";
constexpr auto kNuan5MinRequestInterval = std::chrono::milliseconds(500);
constexpr std::size_t kMaxNuan5RateLimitRetries = 2;
constexpr std::int32_t kExtractRequestTimeoutMs = 60'000;

struct HttpBinaryResponse {
  int status_code = 0;
  std::string body;
};

struct GroupedExtractEntries {
  std::string uid;
  std::vector<std::size_t> entry_indices;
};

auto to_parsed_record(const Nuan5DecodedPhoto& photo) -> ParsedPhotoParamsRecord {
  ParsedPhotoParamsRecord record;
  record.camera_params = photo.camera_params;
  record.camera_focal_length = photo.focal;
  record.rotation = photo.rotation;
  record.aperture_value = photo.apeture;
  if (photo.filter.has_value()) {
    record.filter_id = photo.filter->f;
    record.filter_strength = photo.filter->s;
  }
  record.vignette_intensity = photo.vignette;
  record.vertical = photo.vertical;
  record.bloom_intensity = photo.bloomIntensity;
  record.bloom_threshold = photo.bloomThreshold;
  record.brightness = photo.brightness;
  record.exposure = photo.exposure;
  record.contrast = photo.contrast;
  record.saturation = photo.saturation;
  record.vibrance = photo.vibrance;
  record.highlights = photo.highlights;
  record.shadow = photo.shadow;
  record.nikki_hidden = photo.hide_nikki;
  record.pose_id = photo.pose;
  if (photo.world.has_value()) {
    record.world_id = photo.world->id;
    record.world_name = photo.world->name;
  }
  record.photo_mode = photo.photo_mode;
  if (photo.multiplayer.has_value()) {
    record.multiplayer_json = rfl::json::write(*photo.multiplayer);
  }

  if (photo.light.has_value()) {
    record.light_id = photo.light->l;
    record.light_strength = photo.light->s;
  }

  if (photo.raw.has_value()) {
    if (photo.raw->time.has_value()) {
      record.time_hour = photo.raw->time->h;
      record.time_min = photo.raw->time->m;
    }
    if (photo.raw->pos.has_value()) {
      record.nikki_loc_x = photo.raw->pos->x;
      record.nikki_loc_y = photo.raw->pos->y;
      record.nikki_loc_z = photo.raw->pos->z;
    }
  }
  if (photo.clothes.has_value()) {
    record.nikki_clothes = *photo.clothes;
  }
  if (photo.diy.has_value()) {
    record.nikki_diy_json = rfl::json::write(*photo.diy);
  }

  return record;
}

auto http_post_msgpack(core::AppState& app_state, const std::string& url_utf8,
                       const std::string& msgpack_body)
    -> asio::awaitable<std::expected<HttpBinaryResponse, std::string>> {
  // 响应侧 gzip 压缩协商与解压由 core::http_client 的 WinHTTP 原生解压选项统一处理。
  core::http_client::Request request{
      .method = "POST",
      .url = url_utf8,
      .headers =
          {
              core::http_client::Header{.name = "Content-Type", .value = "application/msgpack"},
          },
      .body = msgpack_body,
      .send_timeout_ms = kExtractRequestTimeoutMs,
      .receive_timeout_ms = kExtractRequestTimeoutMs,
  };

  auto response = co_await core::http_client::fetch(app_state, request);
  if (!response) {
    co_return std::unexpected("Failed to send HTTP request: " + response.error());
  }

  co_return HttpBinaryResponse{
      .status_code = response->status_code,
      .body = std::move(response->body),
  };
}

auto acquire_nuan5_send_slot() -> asio::awaitable<void> {
  static std::mutex gate_mutex;
  static auto next_allowed_at = std::chrono::steady_clock::time_point::min();

  auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor);

  while (true) {
    auto wait_duration = std::chrono::steady_clock::duration::zero();
    {
      std::lock_guard<std::mutex> lock(gate_mutex);
      auto now = std::chrono::steady_clock::now();
      if (now >= next_allowed_at) {
        next_allowed_at = now + kNuan5MinRequestInterval;
        co_return;
      }
      wait_duration = next_allowed_at - now;
    }

    timer.expires_after(wait_duration);
    std::error_code wait_error;
    co_await timer.async_wait(asio::redirect_error(asio::use_awaitable, wait_error));
  }
}

auto decode_photo3_variant_to_record(const std::variant<std::string, Nuan5DecodedPhoto>& item)
    -> ExtractBatchPhotoParamsRecord {
  if (std::holds_alternative<std::string>(item)) {
    return ExtractBatchPhotoParamsRecord{
        .record = std::nullopt,
        .error_message = std::get<std::string>(item),
    };
  }
  return ExtractBatchPhotoParamsRecord{
      .record = to_parsed_record(std::get<Nuan5DecodedPhoto>(item)),
      .error_message = std::nullopt,
  };
}

auto extract_decode_photo3_error(int status_code, const std::string& response_body) -> std::string {
  if (!response_body.empty()) {
    if (auto json = codec::msgpack_to_json(response_body); json) {
      auto maybe_err = rfl::json::read<DecodePhoto3ErrorField, rfl::DefaultIfMissing>(*json);
      if (maybe_err && maybe_err->error.has_value() && !maybe_err->error->empty()) {
        return std::format("HTTP error {}: {}", status_code, *maybe_err->error);
      }
    }
  }
  return std::format("HTTP error: {}", status_code);
}

auto align_decode_photo3_response(const std::vector<scan::PreparedPhotoExtractEntry>& entries,
                                  const std::vector<GroupedExtractEntries>& grouped_entries,
                                  const std::string& response_body)
    -> std::expected<std::vector<ExtractBatchPhotoParamsRecord>, std::string> {
  auto json_result = codec::msgpack_to_json(response_body);
  if (!json_result) {
    return std::unexpected("Invalid decode-photo3 MsgPack: " + json_result.error());
  }

  using Item = std::variant<std::string, Nuan5DecodedPhoto>;
  using Row = std::tuple<std::string, std::vector<Item>>;
  auto rows = rfl::json::read<std::vector<Row>, rfl::DefaultIfMissing>(*json_result);
  if (!rows) {
    auto maybe_err = rfl::json::read<DecodePhoto3ErrorField, rfl::DefaultIfMissing>(*json_result);
    if (maybe_err && maybe_err->error.has_value() && !maybe_err->error->empty()) {
      return std::unexpected(*maybe_err->error);
    }
    return std::unexpected(std::string("Invalid decode-photo3 payload: ") + rows.error().what());
  }

  if (rows->size() != grouped_entries.size()) {
    return std::unexpected(std::format("decode-photo3: group count mismatch (got {}, expected {})",
                                       rows->size(), grouped_entries.size()));
  }

  std::vector<ExtractBatchPhotoParamsRecord> aligned(entries.size());
  for (std::size_t group_idx = 0; group_idx < grouped_entries.size(); ++group_idx) {
    const auto& expected_group = grouped_entries[group_idx];
    const auto& actual_uid = std::get<0>((*rows)[group_idx]);
    const auto& actual_items = std::get<1>((*rows)[group_idx]);

    if (actual_uid != expected_group.uid) {
      return std::unexpected(
          std::format("decode-photo3: uid mismatch at group {} (got {}, expected {})", group_idx,
                      actual_uid, expected_group.uid));
    }
    if (actual_items.size() != expected_group.entry_indices.size()) {
      return std::unexpected(std::format(
          "decode-photo3: uid {} result count mismatch (got {}, expected {})", expected_group.uid,
          actual_items.size(), expected_group.entry_indices.size()));
    }

    for (std::size_t item_idx = 0; item_idx < actual_items.size(); ++item_idx) {
      aligned[expected_group.entry_indices[item_idx]] =
          decode_photo3_variant_to_record(actual_items[item_idx]);
    }
  }

  return aligned;
}

template <typename T>
  requires std::same_as<T, std::string> || std::same_as<T, std::int64_t> ||
           std::same_as<T, double> || std::same_as<T, bool>
auto to_db_param(const std::optional<T>& value) -> core::database::DbParam {
  if (!value) {
    return core::database::DbParam{std::monostate{}};
  }

  if constexpr (std::same_as<T, bool>) {
    return core::database::DbParam{static_cast<std::int64_t>(*value)};
  } else {
    return core::database::DbParam{*value};
  }
}

auto normalize_path_for_like_match(std::string path) -> std::string {
  std::replace(path.begin(), path.end(), '\\', '/');
  return path;
}

auto load_candidate_assets(
    core::AppState& app_state,
    const extensions::infinity_nikki::InfinityNikkiExtractPhotoParamsRequest& request)
    -> std::expected<std::vector<scan::CandidateAssetRow>, std::string> {
  auto only_missing = request.only_missing.value_or(true);

  if (request.folder_id.has_value()) {
    auto folder_result =
        features::gallery::folder::repository::get_folder_by_id(app_state, *request.folder_id);
    if (!folder_result) {
      return std::unexpected("Failed to query folder for manual extract: " + folder_result.error());
    }
    if (!folder_result->has_value()) {
      return std::unexpected("Folder not found for manual extract: " +
                             std::to_string(*request.folder_id));
    }

    auto normalized_folder_path = normalize_path_for_like_match(folder_result->value().path);
    std::string sql = R"(
      SELECT a.id, a.path
      FROM assets a
      LEFT JOIN asset_infinity_nikki_params p ON p.asset_id = a.id
      WHERE a.type = 'photo'
        AND a.missing_at IS NULL
        AND (
          replace(a.path, '\\', '/') = ?
          OR replace(a.path, '\\', '/') LIKE ?
        )
        AND (lower(coalesce(a.extension, '')) IN ('.jpg', '.jpeg')
             OR lower(a.path) LIKE '%.jpg'
             OR lower(a.path) LIKE '%.jpeg')
    )";

    std::vector<core::database::DbParam> params = {
        normalized_folder_path,
        normalized_folder_path + "/%",
    };

    if (only_missing) {
      sql += " AND p.asset_id IS NULL";
    }

    sql += " ORDER BY COALESCE(a.file_modified_at, a.created_at) DESC, a.id DESC";

    auto query_result = core::database::query<scan::CandidateAssetRow>(app_state, sql, params);
    if (!query_result) {
      return std::unexpected("Failed to query manual extract candidate assets: " +
                             query_result.error());
    }

    return query_result.value();
  }

  std::string sql = R"(
    SELECT a.id, a.path
    FROM assets a
    LEFT JOIN asset_infinity_nikki_params p ON p.asset_id = a.id
    WHERE a.type = 'photo'
      AND a.missing_at IS NULL
      AND instr(replace(a.path, '\\', '/'), '/X6Game/Saved/GamePlayPhotos/') > 0
      AND instr(replace(a.path, '\\', '/'), '/NikkiPhotos_HighQuality/') > 0
      AND (lower(coalesce(a.extension, '')) IN ('.jpg', '.jpeg')
           OR lower(a.path) LIKE '%.jpg'
           OR lower(a.path) LIKE '%.jpeg')
  )";

  if (only_missing) {
    sql += " AND p.asset_id IS NULL";
  }

  sql += " ORDER BY COALESCE(a.file_modified_at, a.created_at) DESC, a.id DESC";

  auto query_result = core::database::query<scan::CandidateAssetRow>(app_state, sql, {});
  if (!query_result) {
    return std::unexpected("Failed to query candidate assets: " + query_result.error());
  }

  return query_result.value();
}

auto load_candidate_assets_by_ids(core::AppState& app_state,
                                  const std::vector<std::int64_t>& candidate_asset_ids)
    -> std::expected<std::vector<scan::CandidateAssetRow>, std::string> {
  if (candidate_asset_ids.empty()) {
    return std::vector<scan::CandidateAssetRow>{};
  }

  std::vector<std::int64_t> unique_ids;
  unique_ids.reserve(candidate_asset_ids.size());
  std::unordered_set<std::int64_t> seen_ids;
  seen_ids.reserve(candidate_asset_ids.size());
  // 同一次 scan changes 里可能出现重复路径事件；这里先按 asset_id 去重。
  for (auto asset_id : candidate_asset_ids) {
    if (seen_ids.insert(asset_id).second) {
      unique_ids.push_back(asset_id);
    }
  }

  std::string placeholders;
  placeholders.reserve(unique_ids.size() * 3);
  for (std::size_t i = 0; i < unique_ids.size(); ++i) {
    if (i > 0) {
      placeholders += ", ";
    }
    placeholders += "?";
  }

  std::string sql = std::format(
      R"(
    SELECT a.id, a.path
    FROM assets a
    WHERE a.id IN ({})
      AND a.missing_at IS NULL
      AND a.type = 'photo'
      AND instr(replace(a.path, '\\', '/'), '/X6Game/Saved/GamePlayPhotos/') > 0
      AND instr(replace(a.path, '\\', '/'), '/NikkiPhotos_HighQuality/') > 0
      AND (lower(coalesce(a.extension, '')) IN ('.jpg', '.jpeg')
           OR lower(a.path) LIKE '%.jpg'
           OR lower(a.path) LIKE '%.jpeg')
    ORDER BY COALESCE(a.file_modified_at, a.created_at) DESC, a.id DESC
  )",
      placeholders);

  std::vector<core::database::DbParam> params;
  params.reserve(unique_ids.size());
  for (auto asset_id : unique_ids) {
    params.emplace_back(asset_id);
  }

  auto query_result = core::database::query<scan::CandidateAssetRow>(app_state, sql, params);
  if (!query_result) {
    return std::unexpected("Failed to query incremental candidate assets: " + query_result.error());
  }

  return query_result.value();
}

auto extract_batch_photo_params(core::AppState& app_state,
                                const std::vector<scan::PreparedPhotoExtractEntry>& entries)
    -> asio::awaitable<std::expected<std::vector<ExtractBatchPhotoParamsRecord>, std::string>> {
  if (entries.empty()) {
    co_return std::vector<ExtractBatchPhotoParamsRecord>{};
  }

  std::vector<GroupedExtractEntries> grouped_entries;
  std::unordered_map<std::string, std::size_t> group_index_by_uid;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    auto [it, inserted] = group_index_by_uid.emplace(entry.uid, grouped_entries.size());
    if (inserted) {
      grouped_entries.push_back(GroupedExtractEntries{.uid = entry.uid, .entry_indices = {}});
    }
    grouped_entries[it->second].entry_indices.push_back(i);
  }

  codec::DecodePhoto3Request request_payload{
      .groups = {},
      .share_code = false,
      .raw_id = true,
      .raw_data = true,
  };
  request_payload.groups.reserve(grouped_entries.size());
  for (const auto& group : grouped_entries) {
    codec::DecodePhoto3Group wire_group{.uid = group.uid, .items = {}};
    wire_group.items.reserve(group.entry_indices.size());
    for (auto entry_index : group.entry_indices) {
      const auto& entry = entries[entry_index];
      wire_group.items.push_back(codec::DecodePhoto3Item{
          .hash = entry.md5,
          .data = entry.data,
      });
    }
    request_payload.groups.push_back(std::move(wire_group));
  }

  auto encoded_request = codec::encode_decode_photo3_request(request_payload);
  if (!encoded_request) {
    co_return std::unexpected("Failed to encode decode-photo3 request: " + encoded_request.error());
  }

  std::expected<std::string, std::string> response_body =
      std::unexpected("HTTP response is unavailable");
  for (std::size_t attempt = 0; attempt <= kMaxNuan5RateLimitRetries; ++attempt) {
    co_await acquire_nuan5_send_slot();

    auto response_result =
        co_await http_post_msgpack(app_state, std::string(kExtractApiUrl), *encoded_request);
    if (!response_result) {
      co_return std::unexpected("HTTP error: " + response_result.error());
    }

    if (response_result->status_code == 429) {
      if (attempt >= kMaxNuan5RateLimitRetries) {
        co_return std::unexpected(
            std::format("HTTP error: 429 (rate limit), retries exhausted after {}", attempt));
      }
      continue;
    }

    if (response_result->status_code < 200 || response_result->status_code >= 300) {
      co_return std::unexpected(
          extract_decode_photo3_error(response_result->status_code, response_result->body));
    }

    response_body = std::move(response_result->body);
    break;
  }

  if (!response_body) {
    co_return std::unexpected(response_body.error());
  }

  auto parsed_result =
      align_decode_photo3_response(entries, grouped_entries, response_body.value());
  if (!parsed_result) {
    co_return std::unexpected(parsed_result.error());
  }

  co_return std::move(parsed_result.value());
}

auto upsert_photo_params_batch(core::AppState& app_state, const std::string& uid,
                               const std::vector<ParsedPhotoParamsBatchItem>& items)
    -> std::expected<std::int32_t, std::string> {
  if (items.empty()) {
    return 0;
  }

  auto transaction_result = core::database::execute_transaction(
      app_state, [&](core::AppState& txn_app_state) -> std::expected<std::int32_t, std::string> {
        // 这里故意使用“整个 batch 一个事务”。
        // 目标不是减少 SQL 条数到极致，而是先把最贵的事务提交次数降下来。
        std::string upsert_sql = R"(
          INSERT INTO asset_infinity_nikki_params (
            asset_id, uid, camera_params,
            time_hour, time_min,
            camera_focal_length, rotation, aperture_value,
            filter_id, filter_strength, vignette_intensity,
            light_id, light_strength,
            vertical, bloom_intensity, bloom_threshold, brightness, exposure, contrast, saturation,
            vibrance, highlights, shadow,
            nikki_loc_x, nikki_loc_y, nikki_loc_z,
            nikki_hidden, pose_id, nikki_diy_json,
            world_id, world_name, photo_mode, multiplayer_json
          ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?,
                    ?, ?, ?, ?)
          ON CONFLICT(asset_id) DO UPDATE SET
            uid = excluded.uid,
            camera_params = excluded.camera_params,
            time_hour = excluded.time_hour,
            time_min = excluded.time_min,
            camera_focal_length = excluded.camera_focal_length,
            rotation = excluded.rotation,
            aperture_value = excluded.aperture_value,
            filter_id = excluded.filter_id,
            filter_strength = excluded.filter_strength,
            vignette_intensity = excluded.vignette_intensity,
            light_id = excluded.light_id,
            light_strength = excluded.light_strength,
            vertical = excluded.vertical,
            bloom_intensity = excluded.bloom_intensity,
            bloom_threshold = excluded.bloom_threshold,
            brightness = excluded.brightness,
            exposure = excluded.exposure,
            contrast = excluded.contrast,
            saturation = excluded.saturation,
            vibrance = excluded.vibrance,
            highlights = excluded.highlights,
            shadow = excluded.shadow,
            nikki_loc_x = excluded.nikki_loc_x,
            nikki_loc_y = excluded.nikki_loc_y,
            nikki_loc_z = excluded.nikki_loc_z,
            nikki_hidden = excluded.nikki_hidden,
            pose_id = excluded.pose_id,
            nikki_diy_json = excluded.nikki_diy_json,
            world_id = excluded.world_id,
            world_name = excluded.world_name,
            photo_mode = excluded.photo_mode,
            multiplayer_json = excluded.multiplayer_json
        )";

        std::int32_t inserted_clothes = 0;
        for (const auto& item : items) {
          // 每张照片仍然各自 upsert / clear clothes / insert clothes，
          // 但它们现在被包在同一个事务里，整体成本会低很多。
          const auto& record = item.record;

          std::vector<core::database::DbParam> params = {
              item.asset_id,
              uid,
              to_db_param(record.camera_params),
              to_db_param(record.time_hour),
              to_db_param(record.time_min),
              to_db_param(record.camera_focal_length),
              to_db_param(record.rotation),
              to_db_param(record.aperture_value),
              to_db_param(record.filter_id),
              to_db_param(record.filter_strength),
              to_db_param(record.vignette_intensity),
              to_db_param(record.light_id),
              to_db_param(record.light_strength),
              to_db_param(record.vertical),
              to_db_param(record.bloom_intensity),
              to_db_param(record.bloom_threshold),
              to_db_param(record.brightness),
              to_db_param(record.exposure),
              to_db_param(record.contrast),
              to_db_param(record.saturation),
              to_db_param(record.vibrance),
              to_db_param(record.highlights),
              to_db_param(record.shadow),
              to_db_param(record.nikki_loc_x),
              to_db_param(record.nikki_loc_y),
              to_db_param(record.nikki_loc_z),
              to_db_param(record.nikki_hidden),
              to_db_param(record.pose_id),
              to_db_param(record.nikki_diy_json),
              to_db_param(record.world_id),
              to_db_param(record.world_name),
              to_db_param(record.photo_mode),
              to_db_param(record.multiplayer_json),
          };

          auto upsert_result = core::database::execute(txn_app_state, upsert_sql, params);
          if (!upsert_result) {
            return std::unexpected("Failed to upsert Infinity Nikki params: " +
                                   upsert_result.error());
          }

          auto insert_cloth_result = core::database::execute(
              txn_app_state, "DELETE FROM asset_infinity_nikki_clothes WHERE asset_id = ?",
              {item.asset_id});
          if (!insert_cloth_result) {
            return std::unexpected("Failed to clear existing clothes: " +
                                   insert_cloth_result.error());
          }

          for (const auto cloth_id : record.nikki_clothes) {
            auto insert_cloth_result = core::database::execute(
                txn_app_state,
                "INSERT INTO asset_infinity_nikki_clothes (asset_id, cloth_id) VALUES (?, ?)",
                {item.asset_id, cloth_id});
            if (!insert_cloth_result) {
              return std::unexpected("Failed to insert cloth mapping: " +
                                     insert_cloth_result.error());
            }
            inserted_clothes++;
          }
        }

        return inserted_clothes;
      });

  return transaction_result;
}

}  // namespace extensions::infinity_nikki::photo_extract::infra
