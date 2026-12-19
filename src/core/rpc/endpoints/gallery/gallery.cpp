#include "core/rpc/endpoints/gallery/gallery.hpp"

#include "vendor/std.hpp"

#include "core/rpc/endpoints/gallery/asset.hpp"
#include "core/rpc/endpoints/gallery/download.hpp"
#include "core/rpc/endpoints/gallery/folder.hpp"
#include "core/rpc/endpoints/gallery/tag.hpp"
#include "core/rpc/rpc.hpp"
#include "core/rpc/state.hpp"
#include "core/rpc/types.hpp"
#include "core/state/app_state.hpp"
#include "features/gallery/gallery.hpp"
#include "features/gallery/types.hpp"

namespace core::rpc::endpoints::gallery {

struct StartScanDirectoryResult {
  std::string task_id;
};

// ============= 扫描和索引 RPC 处理函数 =============

auto handle_scan_directory(core::AppState& app_state, const features::gallery::ScanOptions& options)
    -> RpcAwaitable<features::gallery::ScanResult> {
  auto result = co_await features::gallery::scan_directory_async(app_state, options);

  if (!result) {
    co_return std::unexpected(RpcError{.code = static_cast<int>(ErrorCode::ServerError),
                                       .message = "Service error: " + result.error()});
  }

  co_return result.value();
}

auto handle_start_scan_directory(core::AppState& app_state,
                                 const features::gallery::ScanOptions& options)
    -> RpcAwaitable<StartScanDirectoryResult> {
  auto task_id =
      features::gallery::start_scan_task(app_state, features::gallery::ScanTaskRequest{
                                                        .options = options,
                                                        .task_type = "gallery.scanDirectory",
                                                        .error_prefix = "Asset scan failed",
                                                    });
  if (!task_id) {
    const auto code =
        task_id.error().already_running ? ErrorCode::InvalidRequest : ErrorCode::ServerError;
    co_return std::unexpected(
        RpcError{.code = static_cast<int>(code), .message = task_id.error().message});
  }

  co_return StartScanDirectoryResult{.task_id = std::move(task_id.value())};
}

// ============= 缩略图 RPC 处理函数 =============

auto handle_cleanup_thumbnails(core::AppState& app_state,
                               [[maybe_unused]] const EmptyParams& params)
    -> RpcAwaitable<features::gallery::OperationResult> {
  auto result = features::gallery::cleanup_thumbnails(app_state);

  if (!result) {
    co_return std::unexpected(RpcError{.code = static_cast<int>(ErrorCode::ServerError),
                                       .message = "Service error: " + result.error()});
  }

  co_return result.value();
}

// ============= 缩略图统计 RPC 处理函数 =============

auto handle_get_thumbnail_stats(core::AppState& app_state,
                                [[maybe_unused]] const EmptyParams& params)
    -> RpcAwaitable<std::string> {
  auto result = features::gallery::get_thumbnail_stats(app_state);

  if (!result) {
    co_return std::unexpected(RpcError{.code = static_cast<int>(ErrorCode::ServerError),
                                       .message = "Service error: " + result.error()});
  }

  co_return result.value();
}

// ============= RPC 方法注册 =============

auto register_all(core::AppState& app_state) -> void {
  // 缩略图统计和清理只操作应用管理的数据，因此允许 LAN 调用。
  // 注册子模块的 RPC 方法
  asset::register_all(app_state);
  download::register_all(app_state);
  tag::register_all(app_state);
  folder::register_all(app_state);

  // 扫描和索引
  register_method<features::gallery::ScanOptions, features::gallery::ScanResult>(
      app_state, app_state.rpc->registry, "gallery.scanDirectory", handle_scan_directory,
      "Scan directory for asset files and add them to the library. Supports ignore rules and "
      "folder management.");

  register_method<features::gallery::ScanOptions, StartScanDirectoryResult>(
      app_state, app_state.rpc->registry, "gallery.startScanDirectory", handle_start_scan_directory,
      "Create a background scan task for the gallery and return task id immediately.");

  // 缩略图操作
  register_method<EmptyParams, features::gallery::OperationResult>(
      app_state, app_state.rpc->registry, "gallery.cleanupThumbnails", handle_cleanup_thumbnails,
      "Clean up orphaned thumbnail files", AccessLevel::lan);

  register_method<EmptyParams, std::string>(app_state, app_state.rpc->registry,
                                            "gallery.thumbnailStats", handle_get_thumbnail_stats,
                                            "Get thumbnail storage statistics", AccessLevel::lan);
}

}  // namespace core::rpc::endpoints::gallery
