#pragma once

#include "vendor/std.hpp"

namespace extensions::infinity_nikki::photo_extract::codec {

struct DecodePhoto3Item {
  std::string_view hash;
  std::span<const std::uint8_t> data;
};

struct DecodePhoto3Group {
  std::string_view uid;
  std::vector<DecodePhoto3Item> items;
};

struct DecodePhoto3Request {
  std::vector<DecodePhoto3Group> groups;
  bool share_code = false;
  bool raw_id = true;
  bool raw_data = true;
};

auto encode_decode_photo3_request(const DecodePhoto3Request& request)
    -> std::expected<std::string, std::string>;

auto msgpack_to_json(std::string_view msgpack_bytes) -> std::expected<std::string, std::string>;

}  // namespace extensions::infinity_nikki::photo_extract::codec
