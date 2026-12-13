#include "extensions/infinity_nikki/remote_data.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/windows.hpp"

#include "core/http_client/http_client.hpp"
#include "core/http_client/types.hpp"
#include "utils/logger/logger.hpp"
#include "utils/path/path.hpp"

namespace extensions::infinity_nikki::remote_data {

auto local_path(std::string_view filename) -> std::optional<std::filesystem::path> {
  auto directory = utils::path::GetAppDataSubdirectory("cache/infinity_nikki");
  if (!directory) {
    Logger().warn("Cannot access Infinity Nikki data directory: {}", directory.error());
    return std::nullopt;
  }
  return *directory / filename;
}

auto read_local(std::string_view filename) -> std::optional<LocalData> {
  auto path = local_path(filename);
  if (!path) return std::nullopt;

  std::ifstream file(*path, std::ios::binary);
  if (!file) return std::nullopt;
  std::ostringstream body;
  body << file.rdbuf();
  if (!body) return std::nullopt;

  // 以文件修改时间判断是否需要刷新，重启不会重置 6 小时的更新间隔。
  std::error_code ec;
  auto modified = std::filesystem::last_write_time(*path, ec);
  auto now = std::filesystem::file_time_type::clock::now();
  return LocalData{.body = std::move(body).str(),
                   .needs_update = ec || modified > now || now - modified >= std::chrono::hours(6)};
}

auto save_local(std::string_view filename, const std::string& body) -> void {
  auto path = local_path(filename);
  if (!path) return;

  // 同目录替换，写入失败时保留上一份已通过校验的数据。
  auto temporary = *path;
  temporary += std::format(L".{}.tmp", GetCurrentProcessId());
  std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
  if (!file) {
    Logger().warn("Cannot open temporary file for Infinity Nikki {}", filename);
    return;
  }
  file << body;
  file.close();
  if (file && MoveFileExW(temporary.c_str(), path->c_str(), MOVEFILE_REPLACE_EXISTING)) return;

  Logger().warn("Failed to persist Infinity Nikki {}", filename);
  std::error_code ec;
  std::filesystem::remove(temporary, ec);
}

// 只读取公开 JSON。非 2xx 响应按下载失败处理，由加载入口决定回退或重试。
auto download(core::AppState& state, std::string_view url)
    -> asio::awaitable<std::expected<std::string, std::string>> {
  core::http_client::Request request{
      .method = "GET",
      .url = std::string(url),
      .headers = {{.name = "Accept", .value = "application/json"}},
      .connect_timeout_ms = 3000,
      .receive_timeout_ms = 5000,
  };
  auto response = co_await core::http_client::fetch(state, request);
  if (!response) co_return std::unexpected(response.error());
  if (response->status_code < 200 || response->status_code >= 300) {
    co_return std::unexpected(std::format("HTTP status {}", response->status_code));
  }
  co_return std::move(response->body);
}

}  // namespace extensions::infinity_nikki::remote_data
