#pragma once

#include "vendor/std.hpp"

namespace extensions::infinity_nikki::photo_extract::scan {

struct CandidateAssetRow {
  std::int64_t id;
  std::string path;
};

struct PreparedPhotoExtractEntry {
  std::int64_t asset_id;
  std::string uid;
  std::string md5;
  std::vector<std::uint8_t> data;
};

auto is_valid_uid(std::string_view uid) -> bool;

auto prepare_photo_extract_entry(const CandidateAssetRow& candidate,
                                 const std::optional<std::string>& uid_override = std::nullopt)
    -> std::expected<PreparedPhotoExtractEntry, std::string>;

}  // namespace extensions::infinity_nikki::photo_extract::scan
