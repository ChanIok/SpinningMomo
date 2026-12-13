#pragma once

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/asio_concurrent_channel.hpp"

#include "core/async/async.hpp"
#include "core/state/app_state.hpp"
#include "utils/logger/logger.hpp"

namespace extensions::infinity_nikki::remote_data {

// 首次加载完成时关闭通道，唤醒所有等待同一份数据的 RPC。
using Ready = asio::experimental::concurrent_channel<void(asio::error_code)>;

template <typename T>
struct Resource {
  std::string_view filename;
  std::string_view url;
  std::expected<T, std::string> (*parse)(const std::string&);

  std::shared_mutex mutex;
  // 首次加载成功后只替换值，不清空。读者必须在共享锁内完成查询。
  std::optional<T> data;

  // 并发请求共用首次加载任务，资源本身不延长通知通道的生命周期。
  std::weak_ptr<Ready> loading;
  std::chrono::steady_clock::time_point retry_at = std::chrono::steady_clock::time_point::min();
  std::string error;
};

struct LocalData {
  std::string body;
  bool needs_update;
};

auto read_local(std::string_view filename) -> std::optional<LocalData>;
auto save_local(std::string_view filename, const std::string& body) -> void;
auto download(core::AppState& state, std::string_view url)
    -> asio::awaitable<std::expected<std::string, std::string>>;

template <typename T>
auto initialize(core::AppState& state, Resource<T>& resource, std::shared_ptr<Ready> ready)
    -> asio::awaitable<void> {
  if (auto local = read_local(resource.filename)) {
    auto parsed = resource.parse(local->body);
    if (parsed) {
      {
        std::unique_lock lock(resource.mutex);
        resource.data.emplace(std::move(*parsed));
      }
      // 先使用本地数据，过期也不让调用方等待网络。
      if (!local->needs_update) co_return;
      ready->close();
    } else {
      Logger().warn("Invalid local {}: {}", resource.filename, parsed.error());
    }
  }

  auto body = co_await download(state, resource.url);
  // 下载内容通过业务校验后才能覆盖旧文件。写盘失败不影响本次运行使用新数据。
  auto parsed = body.and_then(resource.parse);
  if (parsed) {
    save_local(resource.filename, *body);
    std::unique_lock lock(resource.mutex);
    resource.data.emplace(std::move(*parsed));
  } else {
    Logger().warn("Failed to update {}: {}", resource.filename, parsed.error());
    std::unique_lock lock(resource.mutex);
    // 刷新失败时沿用旧数据；只有完全无数据时，才在 5 分钟后允许按需重试。
    if (!resource.data) {
      resource.error = std::move(parsed.error());
      resource.retry_at = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    }
  }
}

// 每份资源在进程内首次使用时检查文件时间。加载成功后，切换照片不再读盘或请求远端。
// 返回成功仅表示数据可用；调用方须另取读锁，且不能持锁跨越 co_await。
template <typename T>
auto ensure_loaded(core::AppState& state, Resource<T>& resource)
    -> asio::awaitable<std::expected<void, std::string>> {
  {
    std::shared_lock lock(resource.mutex);
    if (resource.data) co_return std::expected<void, std::string>{};
  }

  auto executor = co_await asio::this_coro::executor;
  std::shared_ptr<Ready> ready;
  bool start = false;
  {
    // 释放读锁到取得写锁之间，其他请求可能已完成加载。
    std::unique_lock lock(resource.mutex);
    if (resource.data) co_return std::expected<void, std::string>{};
    if (std::chrono::steady_clock::now() < resource.retry_at) {
      co_return std::unexpected(resource.error);
    }
    ready = resource.loading.lock();
    if (!ready) {
      ready = std::make_shared<Ready>(executor);
      resource.loading = ready;
      start = true;
    }
  }

  if (start) {
    asio::co_spawn(executor, initialize(state, resource, ready), [ready](std::exception_ptr error) {
      core::async::log_exception("Load Infinity Nikki data", error);
      ready->close();
    });
  }

  asio::error_code ec;
  co_await ready->async_receive(asio::redirect_error(asio::use_awaitable, ec));
  if (ec != asio::experimental::error::channel_closed) {
    co_return std::unexpected(ec.message());
  }
  std::shared_lock lock(resource.mutex);
  if (resource.data) co_return std::expected<void, std::string>{};
  co_return std::unexpected(resource.error.empty() ? "Infinity Nikki data unavailable"
                                                   : resource.error);
}

}  // namespace extensions::infinity_nikki::remote_data
