#include "core/rpc/endpoints/gallery/download.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"

#include "core/http_server/state.hpp"
#include "core/rpc/rpc.hpp"
#include "core/rpc/state.hpp"
#include "core/rpc/types.hpp"
#include "core/state/app_state.hpp"
#include "core/worker_pool/worker_pool.hpp"
#include "features/gallery/download/download.hpp"
#include "features/gallery/types.hpp"

namespace core::rpc::endpoints::gallery::download {
namespace {

struct PrepareDownloadResponse {
  std::string download_url;
  std::string local_download_url;
  std::string file_name;
  std::int64_t failed_count = 0;
};

constexpr std::string_view kDownloadUrlPrefix = "/downloads/";

// 将后台准备结果转换成包含下载地址和用户提示信息的 RPC 响应。
auto make_download_response(const core::AppState& app_state,
                            const features::gallery::download::PrepareDownloadResult& prepared)
    -> std::expected<PrepareDownloadResponse, std::string> {
  // 先保留文件名和失败数量，下面只补充实际可用的下载路径。
  PrepareDownloadResponse response{
      .file_name = prepared.file_name,
      .failed_count = prepared.failed_count,
  };

  // 单文件直接引用资产路由，多文件引用临时归档路由。
  if (prepared.asset_id.has_value()) {
    response.download_url =
        std::format("{}assets/{}", kDownloadUrlPrefix, prepared.asset_id.value());
  } else if (!prepared.archive_token.empty()) {
    response.download_url =
        std::format("{}archives/{}.zip", kDownloadUrlPrefix, prepared.archive_token);
  } else {
    return response;
  }

  // 本地 WebView 需要 HTTP 服务端口；服务未启动时整个响应无法交付。
  if (!app_state.http_server) {
    return std::unexpected("HTTP server state is not available");
  }
  response.local_download_url =
      std::format("http://127.0.0.1:{}{}", app_state.http_server->port, response.download_url);
  return response;
}

// 接收图库下载准备结果并转换为 RPC 响应。
auto handle_prepare_download(core::AppState& app_state,
                             const features::gallery::PrepareDownloadParams& params)
    -> RpcAwaitable<PrepareDownloadResponse> {
  // ZIP 准备会等待磁盘读写和 PowerShell 压缩，放到 WorkerPool，避免阻塞 RPC 协程线程。
  auto result = co_await core::worker_pool::run(app_state, [&app_state, ids = params.ids]() {
    return features::gallery::download::prepare(app_state, ids);
  });
  if (!result) {
    co_return std::unexpected(
        RpcError{.code = static_cast<int>(ErrorCode::ServerError), .message = result.error()});
  }

  auto response = make_download_response(app_state, result.value());
  if (!response) {
    co_return std::unexpected(
        RpcError{.code = static_cast<int>(ErrorCode::ServerError), .message = response.error()});
  }

  co_return response.value();
}

}  // namespace

auto register_all(core::AppState& app_state) -> void {
  // 仅向已认证的本机或局域网客户端开放下载准备。
  register_method<features::gallery::PrepareDownloadParams, PrepareDownloadResponse>(
      app_state, app_state.rpc->registry, "gallery.prepareDownload", handle_prepare_download,
      "Prepare a direct asset download or a flat ZIP archive for selected gallery assets",
      AccessLevel::lan);
}

}  // namespace core::rpc::endpoints::gallery::download
