#include "extensions/infinity_nikki/photo_extract/codec.hpp"

#include "vendor/std.hpp"

#include "vendor/yyjson.hpp"

namespace extensions::infinity_nikki::photo_extract::codec {

namespace {

constexpr std::size_t kMaxMsgPackDepth = 64;

class MsgPackWriter {
 public:
  explicit MsgPackWriter(std::size_t reserve_bytes = 0) { buffer_.reserve(reserve_bytes); }

  auto write_uint(std::uint64_t value) -> void {
    if (value <= 0x7Fu) {
      push_byte(static_cast<std::uint8_t>(value));
    } else if (value <= 0xFFu) {
      push_byte(0xCC);
      push_byte(static_cast<std::uint8_t>(value));
    } else if (value <= 0xFFFFu) {
      push_byte(0xCD);
      push_be16(static_cast<std::uint16_t>(value));
    } else if (value <= 0xFFFFFFFFu) {
      push_byte(0xCE);
      push_be32(static_cast<std::uint32_t>(value));
    } else {
      push_byte(0xCF);
      push_be64(value);
    }
  }

  auto write_bool(bool value) -> void { push_byte(value ? 0xC3 : 0xC2); }

  auto write_str(std::string_view value) -> std::expected<void, std::string> {
    const auto len = value.size();
    if (len > (std::numeric_limits<std::uint32_t>::max)()) {
      return std::unexpected("MsgPack string exceeds 32-bit length limit");
    }

    if (len <= 31) {
      push_byte(static_cast<std::uint8_t>(0xA0 | len));
    } else if (len <= 0xFFu) {
      push_byte(0xD9);
      push_byte(static_cast<std::uint8_t>(len));
    } else if (len <= 0xFFFFu) {
      push_byte(0xDA);
      push_be16(static_cast<std::uint16_t>(len));
    } else {
      push_byte(0xDB);
      push_be32(static_cast<std::uint32_t>(len));
    }

    buffer_.append(value.data(), len);
    return {};
  }

  auto write_bin(std::span<const std::uint8_t> value) -> std::expected<void, std::string> {
    const auto len = value.size();
    if (len > (std::numeric_limits<std::uint32_t>::max)()) {
      return std::unexpected("MsgPack binary payload exceeds 32-bit length limit");
    }

    if (len <= 0xFFu) {
      push_byte(0xC4);
      push_byte(static_cast<std::uint8_t>(len));
    } else if (len <= 0xFFFFu) {
      push_byte(0xC5);
      push_be16(static_cast<std::uint16_t>(len));
    } else {
      push_byte(0xC6);
      push_be32(static_cast<std::uint32_t>(len));
    }

    if (len > 0) {
      buffer_.append(reinterpret_cast<const char*>(value.data()), len);
    }
    return {};
  }

  auto write_array_header(std::size_t count) -> std::expected<void, std::string> {
    if (count > (std::numeric_limits<std::uint32_t>::max)()) {
      return std::unexpected("MsgPack array exceeds 32-bit length limit");
    }

    if (count <= 15) {
      push_byte(static_cast<std::uint8_t>(0x90 | count));
    } else if (count <= 0xFFFFu) {
      push_byte(0xDC);
      push_be16(static_cast<std::uint16_t>(count));
    } else {
      push_byte(0xDD);
      push_be32(static_cast<std::uint32_t>(count));
    }
    return {};
  }

  auto write_map_header(std::size_t count) -> std::expected<void, std::string> {
    if (count > (std::numeric_limits<std::uint32_t>::max)()) {
      return std::unexpected("MsgPack map exceeds 32-bit length limit");
    }

    if (count <= 15) {
      push_byte(static_cast<std::uint8_t>(0x80 | count));
    } else if (count <= 0xFFFFu) {
      push_byte(0xDE);
      push_be16(static_cast<std::uint16_t>(count));
    } else {
      push_byte(0xDF);
      push_be32(static_cast<std::uint32_t>(count));
    }
    return {};
  }

  auto take() -> std::string { return std::move(buffer_); }

 private:
  auto push_byte(std::uint8_t byte) -> void { buffer_.push_back(static_cast<char>(byte)); }

  auto push_be16(std::uint16_t value) -> void {
    push_byte(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    push_byte(static_cast<std::uint8_t>(value & 0xFFu));
  }

  auto push_be32(std::uint32_t value) -> void {
    push_byte(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    push_byte(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    push_byte(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    push_byte(static_cast<std::uint8_t>(value & 0xFFu));
  }

  auto push_be64(std::uint64_t value) -> void {
    for (int shift = 56; shift >= 0; shift -= 8) {
      push_byte(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
  }

  std::string buffer_;
};

class MsgPackCursor {
 public:
  explicit MsgPackCursor(std::string_view input)
      : data_(reinterpret_cast<const std::uint8_t*>(input.data())), size_(input.size()) {}

  [[nodiscard]] auto remaining() const -> std::size_t { return size_ - pos_; }

  auto read_u8() -> std::expected<std::uint8_t, std::string> {
    if (remaining() < 1) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    return data_[pos_++];
  }

  auto read_be16() -> std::expected<std::uint16_t, std::string> {
    if (remaining() < 2) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    auto value = static_cast<std::uint16_t>((static_cast<std::uint16_t>(data_[pos_]) << 8) |
                                            static_cast<std::uint16_t>(data_[pos_ + 1]));
    pos_ += 2;
    return value;
  }

  auto read_be32() -> std::expected<std::uint32_t, std::string> {
    if (remaining() < 4) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    auto value = (static_cast<std::uint32_t>(data_[pos_]) << 24) |
                 (static_cast<std::uint32_t>(data_[pos_ + 1]) << 16) |
                 (static_cast<std::uint32_t>(data_[pos_ + 2]) << 8) |
                 static_cast<std::uint32_t>(data_[pos_ + 3]);
    pos_ += 4;
    return value;
  }

  auto read_be64() -> std::expected<std::uint64_t, std::string> {
    if (remaining() < 8) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      value = (value << 8) | static_cast<std::uint64_t>(data_[pos_ + i]);
    }
    pos_ += 8;
    return value;
  }

  auto read_bytes(std::size_t length) -> std::expected<const char*, std::string> {
    if (remaining() < length) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    const auto* ptr = reinterpret_cast<const char*>(data_ + pos_);
    pos_ += length;
    return ptr;
  }

  auto skip(std::size_t length) -> std::expected<void, std::string> {
    if (remaining() < length) {
      return std::unexpected("Unexpected end of MsgPack input");
    }
    pos_ += length;
    return {};
  }

 private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t pos_ = 0;
};

auto read_map_key(MsgPackCursor& cursor, yyjson_mut_doc* doc)
    -> std::expected<yyjson_mut_val*, std::string> {
  auto tag_result = cursor.read_u8();
  if (!tag_result) {
    return std::unexpected(tag_result.error());
  }
  const auto tag = *tag_result;

  auto make_str_key = [&](std::size_t len) -> std::expected<yyjson_mut_val*, std::string> {
    auto bytes = cursor.read_bytes(len);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }
    auto* key = yyjson_mut_strncpy(doc, *bytes, len);
    if (key == nullptr) {
      return std::unexpected("Failed to allocate JSON string key");
    }
    return key;
  };

  auto make_uint_key = [&](std::uint64_t val) -> std::expected<yyjson_mut_val*, std::string> {
    auto text = std::to_string(val);
    auto* key = yyjson_mut_strncpy(doc, text.data(), text.size());
    if (key == nullptr) {
      return std::unexpected("Failed to allocate JSON numeric key");
    }
    return key;
  };

  auto make_sint_key = [&](std::int64_t val) -> std::expected<yyjson_mut_val*, std::string> {
    auto text = std::to_string(val);
    auto* key = yyjson_mut_strncpy(doc, text.data(), text.size());
    if (key == nullptr) {
      return std::unexpected("Failed to allocate JSON numeric key");
    }
    return key;
  };

  if (tag <= 0x7Fu) {
    return make_uint_key(tag);
  }
  if (tag >= 0xE0u) {
    return make_sint_key(static_cast<std::int8_t>(tag));
  }
  if (tag >= 0xA0u && tag <= 0xBFu) {
    return make_str_key(static_cast<std::size_t>(tag & 0x1Fu));
  }

  switch (tag) {
    case 0xD9: {
      auto len = cursor.read_u8();
      if (!len) return std::unexpected(len.error());
      return make_str_key(*len);
    }
    case 0xDA: {
      auto len = cursor.read_be16();
      if (!len) return std::unexpected(len.error());
      return make_str_key(*len);
    }
    case 0xDB: {
      auto len = cursor.read_be32();
      if (!len) return std::unexpected(len.error());
      return make_str_key(*len);
    }
    case 0xCC: {
      auto val = cursor.read_u8();
      if (!val) return std::unexpected(val.error());
      return make_uint_key(*val);
    }
    case 0xCD: {
      auto val = cursor.read_be16();
      if (!val) return std::unexpected(val.error());
      return make_uint_key(*val);
    }
    case 0xCE: {
      auto val = cursor.read_be32();
      if (!val) return std::unexpected(val.error());
      return make_uint_key(*val);
    }
    case 0xCF: {
      auto val = cursor.read_be64();
      if (!val) return std::unexpected(val.error());
      return make_uint_key(*val);
    }
    case 0xD0: {
      auto val = cursor.read_u8();
      if (!val) return std::unexpected(val.error());
      return make_sint_key(static_cast<std::int8_t>(*val));
    }
    case 0xD1: {
      auto val = cursor.read_be16();
      if (!val) return std::unexpected(val.error());
      return make_sint_key(static_cast<std::int16_t>(*val));
    }
    case 0xD2: {
      auto val = cursor.read_be32();
      if (!val) return std::unexpected(val.error());
      return make_sint_key(static_cast<std::int32_t>(*val));
    }
    case 0xD3: {
      auto val = cursor.read_be64();
      if (!val) return std::unexpected(val.error());
      return make_sint_key(static_cast<std::int64_t>(*val));
    }
    default:
      return std::unexpected(std::format("Unsupported MsgPack map key tag: 0x{:02X}", tag));
  }
}

auto decode_value(MsgPackCursor& cursor, yyjson_mut_doc* doc, std::size_t depth)
    -> std::expected<yyjson_mut_val*, std::string> {
  if (depth > kMaxMsgPackDepth) {
    return std::unexpected("MsgPack nesting depth exceeded");
  }

  auto tag_result = cursor.read_u8();
  if (!tag_result) {
    return std::unexpected(tag_result.error());
  }
  const auto tag = *tag_result;

  auto decode_str = [&](std::size_t len) -> std::expected<yyjson_mut_val*, std::string> {
    auto bytes = cursor.read_bytes(len);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }
    auto* val = yyjson_mut_strncpy(doc, *bytes, len);
    if (val == nullptr) {
      return std::unexpected("Failed to allocate JSON string value");
    }
    return val;
  };

  auto decode_array = [&](std::size_t count) -> std::expected<yyjson_mut_val*, std::string> {
    if (count > cursor.remaining()) {
      return std::unexpected("MsgPack array length exceeds remaining bytes");
    }
    auto* arr = yyjson_mut_arr(doc);
    if (arr == nullptr) {
      return std::unexpected("Failed to allocate JSON array");
    }
    for (std::size_t i = 0; i < count; ++i) {
      auto elem = decode_value(cursor, doc, depth + 1);
      if (!elem) {
        return std::unexpected(elem.error());
      }
      yyjson_mut_arr_append(arr, *elem);
    }
    return arr;
  };

  auto decode_map = [&](std::size_t count) -> std::expected<yyjson_mut_val*, std::string> {
    if (count > cursor.remaining() / 2) {
      return std::unexpected("MsgPack map length exceeds remaining bytes");
    }
    auto* obj = yyjson_mut_obj(doc);
    if (obj == nullptr) {
      return std::unexpected("Failed to allocate JSON object");
    }
    for (std::size_t i = 0; i < count; ++i) {
      auto key = read_map_key(cursor, doc);
      if (!key) {
        return std::unexpected(key.error());
      }
      auto val = decode_value(cursor, doc, depth + 1);
      if (!val) {
        return std::unexpected(val.error());
      }
      yyjson_mut_obj_add(obj, *key, *val);
    }
    return obj;
  };

  auto skip_bin_or_ext = [&](std::size_t len) -> std::expected<yyjson_mut_val*, std::string> {
    if (auto skipped = cursor.skip(len); !skipped) {
      return std::unexpected(skipped.error());
    }
    auto* val = yyjson_mut_null(doc);
    if (val == nullptr) {
      return std::unexpected("Failed to allocate JSON null value");
    }
    return val;
  };

  if (tag <= 0x7Fu) {
    return yyjson_mut_uint(doc, tag);
  }
  if (tag >= 0xE0u) {
    return yyjson_mut_sint(doc, static_cast<std::int8_t>(tag));
  }
  if (tag >= 0x80u && tag <= 0x8Fu) {
    return decode_map(static_cast<std::size_t>(tag & 0x0Fu));
  }
  if (tag >= 0x90u && tag <= 0x9Fu) {
    return decode_array(static_cast<std::size_t>(tag & 0x0Fu));
  }
  if (tag >= 0xA0u && tag <= 0xBFu) {
    return decode_str(static_cast<std::size_t>(tag & 0x1Fu));
  }

  switch (tag) {
    case 0xC0:
      return yyjson_mut_null(doc);
    case 0xC1:
      return std::unexpected("Invalid MsgPack tag 0xC1");
    case 0xC2:
      return yyjson_mut_bool(doc, false);
    case 0xC3:
      return yyjson_mut_bool(doc, true);
    case 0xC4: {
      auto len = cursor.read_u8();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(*len);
    }
    case 0xC5: {
      auto len = cursor.read_be16();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(*len);
    }
    case 0xC6: {
      auto len = cursor.read_be32();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(*len);
    }
    case 0xC7: {
      auto len = cursor.read_u8();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(static_cast<std::size_t>(*len) + 1);
    }
    case 0xC8: {
      auto len = cursor.read_be16();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(static_cast<std::size_t>(*len) + 1);
    }
    case 0xC9: {
      auto len = cursor.read_be32();
      if (!len) return std::unexpected(len.error());
      return skip_bin_or_ext(static_cast<std::size_t>(*len) + 1);
    }
    case 0xCA: {
      auto bits = cursor.read_be32();
      if (!bits) return std::unexpected(bits.error());
      auto value = static_cast<double>(std::bit_cast<float>(*bits));
      return std::isfinite(value) ? yyjson_mut_real(doc, value) : yyjson_mut_null(doc);
    }
    case 0xCB: {
      auto bits = cursor.read_be64();
      if (!bits) return std::unexpected(bits.error());
      auto value = std::bit_cast<double>(*bits);
      return std::isfinite(value) ? yyjson_mut_real(doc, value) : yyjson_mut_null(doc);
    }
    case 0xCC: {
      auto val = cursor.read_u8();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_uint(doc, *val);
    }
    case 0xCD: {
      auto val = cursor.read_be16();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_uint(doc, *val);
    }
    case 0xCE: {
      auto val = cursor.read_be32();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_uint(doc, *val);
    }
    case 0xCF: {
      auto val = cursor.read_be64();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_uint(doc, *val);
    }
    case 0xD0: {
      auto val = cursor.read_u8();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_sint(doc, static_cast<std::int8_t>(*val));
    }
    case 0xD1: {
      auto val = cursor.read_be16();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_sint(doc, static_cast<std::int16_t>(*val));
    }
    case 0xD2: {
      auto val = cursor.read_be32();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_sint(doc, static_cast<std::int32_t>(*val));
    }
    case 0xD3: {
      auto val = cursor.read_be64();
      if (!val) return std::unexpected(val.error());
      return yyjson_mut_sint(doc, static_cast<std::int64_t>(*val));
    }
    case 0xD4:
      return skip_bin_or_ext(2);
    case 0xD5:
      return skip_bin_or_ext(3);
    case 0xD6:
      return skip_bin_or_ext(5);
    case 0xD7:
      return skip_bin_or_ext(9);
    case 0xD8:
      return skip_bin_or_ext(17);
    case 0xD9: {
      auto len = cursor.read_u8();
      if (!len) return std::unexpected(len.error());
      return decode_str(*len);
    }
    case 0xDA: {
      auto len = cursor.read_be16();
      if (!len) return std::unexpected(len.error());
      return decode_str(*len);
    }
    case 0xDB: {
      auto len = cursor.read_be32();
      if (!len) return std::unexpected(len.error());
      return decode_str(*len);
    }
    case 0xDC: {
      auto count = cursor.read_be16();
      if (!count) return std::unexpected(count.error());
      return decode_array(*count);
    }
    case 0xDD: {
      auto count = cursor.read_be32();
      if (!count) return std::unexpected(count.error());
      return decode_array(*count);
    }
    case 0xDE: {
      auto count = cursor.read_be16();
      if (!count) return std::unexpected(count.error());
      return decode_map(*count);
    }
    case 0xDF: {
      auto count = cursor.read_be32();
      if (!count) return std::unexpected(count.error());
      return decode_map(*count);
    }
    default:
      return std::unexpected(std::format("Unsupported MsgPack tag: 0x{:02X}", tag));
  }
}

}  // namespace

auto encode_decode_photo3_request(const DecodePhoto3Request& request)
    -> std::expected<std::string, std::string> {
  std::size_t estimated_size = 64;
  for (const auto& group : request.groups) {
    estimated_size += group.uid.size() + 16;
    for (const auto& item : group.items) {
      estimated_size += item.hash.size() + item.data.size() + 16;
    }
  }

  MsgPackWriter writer(estimated_size);
  const std::size_t field_count = 4 + (request.share_code ? 1 : 0);
  if (auto res = writer.write_map_header(field_count); !res) {
    return std::unexpected(res.error());
  }

  if (auto res = writer.write_str("v"); !res) return std::unexpected(res.error());
  writer.write_uint(1);

  if (auto res = writer.write_str("groups"); !res) return std::unexpected(res.error());
  if (auto res = writer.write_array_header(request.groups.size()); !res) {
    return std::unexpected(res.error());
  }

  for (const auto& group : request.groups) {
    if (auto res = writer.write_array_header(2); !res) return std::unexpected(res.error());
    if (auto res = writer.write_str(group.uid); !res) return std::unexpected(res.error());
    if (auto res = writer.write_array_header(group.items.size()); !res) {
      return std::unexpected(res.error());
    }
    for (const auto& item : group.items) {
      if (auto res = writer.write_array_header(2); !res) return std::unexpected(res.error());
      if (auto res = writer.write_str(item.hash); !res) return std::unexpected(res.error());
      if (auto res = writer.write_bin(item.data); !res) return std::unexpected(res.error());
    }
  }

  if (request.share_code) {
    if (auto res = writer.write_str("share_code"); !res) return std::unexpected(res.error());
    writer.write_bool(true);
  }

  if (auto res = writer.write_str("raw_id"); !res) return std::unexpected(res.error());
  writer.write_bool(request.raw_id);

  if (auto res = writer.write_str("raw_data"); !res) return std::unexpected(res.error());
  writer.write_bool(request.raw_data);

  return writer.take();
}

auto msgpack_to_json(std::string_view msgpack_bytes) -> std::expected<std::string, std::string> {
  if (msgpack_bytes.empty()) {
    return std::unexpected("MsgPack payload is empty");
  }

  std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(yyjson_mut_doc_new(nullptr),
                                                                      &yyjson_mut_doc_free);
  if (!doc) {
    return std::unexpected("Failed to allocate yyjson document");
  }

  MsgPackCursor cursor(msgpack_bytes);
  auto root = decode_value(cursor, doc.get(), 0);
  if (!root) {
    return std::unexpected(root.error());
  }
  if (cursor.remaining() != 0) {
    return std::unexpected(
        std::format("Unexpected {} trailing byte(s) in MsgPack payload", cursor.remaining()));
  }
  if (*root == nullptr) {
    return std::unexpected("Failed to allocate root JSON value");
  }

  yyjson_mut_doc_set_root(doc.get(), *root);

  std::size_t json_len = 0;
  yyjson_write_err write_err{};
  std::unique_ptr<char, decltype(&std::free)> raw_json(
      yyjson_mut_write_opts(doc.get(), YYJSON_WRITE_NOFLAG, nullptr, &json_len, &write_err),
      &std::free);
  if (!raw_json) {
    return std::unexpected(std::format("Failed to serialize decoded MsgPack to JSON: {}",
                                       write_err.msg ? write_err.msg : "unknown error"));
  }

  return std::string(raw_json.get(), json_len);
}

}  // namespace extensions::infinity_nikki::photo_extract::codec
