#include "features/gallery/gallery.hpp"

#include "vendor/std.hpp"

#include "vendor/asio.hpp"
#include "vendor/wil.hpp"
#include "vendor/windows/mfapi.hpp"

#include "core/async/completion.hpp"
#include "core/rpc/notification_hub.hpp"
#include "core/state/app_state.hpp"
#include "core/tasks/tasks.hpp"
#include "features/gallery/asset/thumbnail.hpp"
#include "features/gallery/download/download.hpp"
#include "features/gallery/folder/repository.hpp"
#include "features/gallery/folder/service.hpp"
#include "features/gallery/ignore/service.hpp"
#include "features/gallery/root_availability.hpp"
#include "features/gallery/scanner/common.hpp"
#include "features/gallery/scanner/scanner.hpp"
#include "features/gallery/state.hpp"
#include "features/gallery/static_resolver.hpp"
#include "features/gallery/types.hpp"
#include "features/gallery/watcher/watcher.hpp"
#include "utils/logger/logger.hpp"
#include "utils/path/path.hpp"

namespace features::gallery {

// 为输出目录补齐 Gallery 默认支持的媒体扩展名。
auto make_bootstrap_scan_options(const std::filesystem::path& directory) -> ScanOptions {
  ScanOptions options;
  options.directory = directory.string();
  options.supported_extensions = scanner::common::default_supported_extensions();
  return options;
}

auto scan_directory(core::AppState& app_state, const ScanOptions& options,
                    std::function<void(const ScanProgress&)> progress_callback = nullptr)
    -> std::expected<ScanResult, std::string>;

auto run_scan_directory_noexcept(core::AppState& app_state, const ScanOptions& options,
                                 std::function<void(const ScanProgress&)> progress_callback =
                                     nullptr) -> std::expected<ScanResult, std::string> {
  try {
    return scan_directory(app_state, options, std::move(progress_callback));
  } catch (const std::exception& e) {
    return std::unexpected(std::string("Asset scan failed with exception: ") + e.what());
  } catch (...) {
    return std::unexpected("Asset scan failed with unknown exception");
  }
}

// 在全局编排线程中扫描当前输出目录，并把它接入 Gallery 的持续监听。
auto ensure_output_directory_media_source(core::AppState& app_state,
                                          const std::string& output_dir_path) -> void {
  auto output_dir_result = utils::path::GetOutputDirectory(output_dir_path);
  if (!output_dir_result) {
    Logger().warn("Failed to resolve output directory for gallery sync: {}",
                  output_dir_result.error());
    return;
  }

  auto output_dir = output_dir_result.value();
  auto enqueued = watcher::enqueue_explicit_scan(
      app_state, output_dir, [&app_state, output_dir](bool cancelled) {
        if (cancelled) {
          return;
        }

        auto scan_result =
            run_scan_directory_noexcept(app_state, make_bootstrap_scan_options(output_dir));
        if (!scan_result) {
          Logger().warn("Failed to scan output directory for gallery sync '{}': {}",
                        output_dir.string(), scan_result.error());
          return;
        }

        Logger().info("Output directory added to gallery sources: {}", output_dir.string());
        core::rpc::notification_hub::send_notification(app_state, "gallery.changed");
      });

  if (!enqueued) {
    Logger().warn("Skip output-directory gallery sync: {}", enqueued.error());
  }
}

// ============= 初始化和清理 =============

// 浏览已有图库只需本地资源，不访问任何监控根。
auto initialize(core::AppState& app_state) -> std::expected<void, std::string> {
  try {
    app_state.gallery->shutdown_requested.store(false, std::memory_order_release);
    // 每次初始化创建新的停止源，保证本轮 Gallery 扫描拿到未停止的 token。
    app_state.gallery->scan_stop_source = std::stop_source{};

    if (auto result = asset::thumbnail::ensure_thumbnails_directory_exists(app_state); !result) {
      return std::unexpected(result.error());
    }

    static_resolver::register_http_resolvers(app_state);
    static_resolver::register_thumbnail_host_mapping(app_state);
    Logger().info("Gallery static resources registered, thumbnail directory: {}",
                  app_state.gallery->thumbnails_directory.string());
    return {};
  } catch (const std::exception& e) {
    return std::unexpected("Failed to prepare gallery static resources: " + std::string(e.what()));
  }
}

// 执行 Gallery 后台启动任务：准备资源后恢复 watcher，并让外部扩展接入。
auto run_startup_task(core::AppState& app_state, std::function<void(core::AppState&)> after_ready,
                      std::stop_token stop_token) -> void {
  try {
    Logger().info("Gallery startup initialization started");

    // 归档只服务于上一次进程，正常传输完成后会立即删除；这里回收崩溃遗留物。
    features::gallery::download::cleanup_stale_files();

    // watcher 恢复和缩略图对账都可能通过 SourceReader 分析视频。
    const auto hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) {
      Logger().error("Failed to initialize Media Foundation for gallery: {}", hr);
      return;
    }
    app_state.gallery->media_foundation_started = true;

    if (auto result = root_availability::initialize(app_state); !result) {
      Logger().warn("Failed to initialize gallery root availability: {}", result.error());
      return;
    }

    if (auto result = folder::service::ensure_all_root_folder_webview_mappings(app_state);
        !result) {
      Logger().warn("Failed to sync gallery root WebView mappings: {}", result.error());
      return;
    }

    // 退出已开始时不再注册 watcher 和扩展回调，避免和清理流程交错。
    if (stop_token.stop_requested()) {
      Logger().info("Stop Gallery startup initialization: shutdown has been requested");
      return;
    }

    if (auto watcher_restore_result =
            features::gallery::watcher::restore_watchers_from_db(app_state);
        !watcher_restore_result) {
      Logger().warn("Gallery watcher registration restore failed: {}",
                    watcher_restore_result.error());
    }

    // Gallery 根状态就绪后再通知外部扩展接入同一套 watcher。
    if (after_ready) {
      after_ready(app_state);
    }

    if (!stop_token.stop_requested()) {
      // 复用 Gallery 启动线程串行恢复，避免占用并等待扫描内部使用的 WorkerPool。
      auto watcher_start_result = features::gallery::watcher::start_registered_watchers(app_state);
      if (!watcher_start_result && !stop_token.stop_requested()) {
        Logger().warn("Gallery watcher startup recovery failed: {}", watcher_start_result.error());
      }
    }

    Logger().info("Gallery startup initialization completed");
  } catch (const std::exception& e) {
    Logger().warn("Gallery startup initialization crashed: {}", e.what());
  } catch (...) {
    Logger().warn("Gallery startup initialization crashed with unknown error");
  }
}

auto start_background_tasks(core::AppState& app_state,
                            std::function<void(core::AppState&)> after_ready)
    -> std::expected<void, std::string> {
  try {
    app_state.gallery->startup_initialization_thread = std::jthread(
        [&app_state, after_ready = std::move(after_ready)](std::stop_token stop_token) mutable {
          run_startup_task(app_state, std::move(after_ready), stop_token);
        });
    return {};
  } catch (const std::exception& e) {
    return std::unexpected("Failed to start Gallery startup initialization thread: " +
                           std::string(e.what()));
  }
}

// 清理 Gallery 模块：先收敛后台启动和 watcher，再释放资源。
auto cleanup(core::AppState& app_state,
             std::function<void(core::AppState&)> before_watchers_shutdown) -> void {
  try {
    Logger().info("Cleaning up gallery module resources...");

    // 先通知所有扫描停止，避免退出阶段继续读取文件或生成缩略图。
    app_state.gallery->shutdown_requested.store(true, std::memory_order_release);
    app_state.gallery->scan_stop_source.request_stop();

    // 等待启动线程结束，避免它继续注册 WebView 映射或 watcher。
    app_state.gallery->startup_initialization_thread.request_stop();
    if (app_state.gallery->startup_initialization_thread.joinable()) {
      app_state.gallery->startup_initialization_thread.join();
    }

    // 外部扩展先解绑自己的 watcher，再由 Gallery 统一关闭剩余 watcher。
    if (before_watchers_shutdown) {
      before_watchers_shutdown(app_state);
    }
    features::gallery::watcher::shutdown_watchers(app_state);

    // 等所有扫描离开共享区后再释放 Media Foundation 和缩略图路径等运行资源。
    std::unique_lock<std::shared_mutex> scan_lifetime_lock(app_state.gallery->scan_lifetime_mutex);

    // 注销静态服务解析器
    static_resolver::unregister_all_resolvers(app_state);

    // 重置缩略图路径状态
    app_state.gallery->thumbnails_directory.clear();

    if (app_state.gallery->media_foundation_started) {
      MFShutdown();
      app_state.gallery->media_foundation_started = false;
    }

    Logger().info("Gallery module cleanup completed");
  } catch (const std::exception& e) {
    Logger().error("Exception during asset module cleanup: {}", e.what());
  }
}

// ============= 扫描和索引 =============

// 扫描指定目录并补齐缺失缩略图，成功后确保对应 watcher 已注册
auto scan_directory(core::AppState& app_state, const ScanOptions& options,
                    std::function<void(const ScanProgress&)> progress_callback)
    -> std::expected<ScanResult, std::string> {
  auto stop_token = app_state.gallery->scan_stop_source.get_token();
  // 一个业务扫描全程持有共享锁，cleanup 会在释放媒体资源前等待它结束。
  std::shared_lock<std::shared_mutex> scan_lifetime_lock(app_state.gallery->scan_lifetime_mutex);
  if (stop_token.stop_requested()) {
    return std::unexpected("Asset scan cancelled");
  }

  auto scan_result =
      scanner::scan_asset_directory(app_state, options, std::move(progress_callback));
  if (!scan_result) {
    Logger().error("Asset scan failed: {}", scan_result.error());
    return std::unexpected("Asset scan failed: " + scan_result.error());
  }

  auto result = scan_result.value();
  Logger().info("Asset scan completed. Total: {}, New: {}, Updated: {}, Errors: {}",
                result.total_files, result.new_items, result.updated_items, result.errors.size());

  if (stop_token.stop_requested()) {
    return std::unexpected("Asset scan cancelled");
  }

  // 手动/显式扫描后只做当前目录的“缺失缩略图补回”，
  // 不在这里顺手做全局孤儿清理，避免把启动级别的缓存对账混进日常扫描。
  if (!options.rebuild_thumbnails.value_or(false)) {
    auto thumbnail_repair_result = asset::thumbnail::repair_missing_thumbnails(
        app_state, std::filesystem::path(options.directory), kDefaultThumbnailShortEdge);
    if (!thumbnail_repair_result) {
      Logger().warn("Gallery thumbnail repair failed after scan '{}': {}", options.directory,
                    thumbnail_repair_result.error());
    } else {
      const auto& stats = thumbnail_repair_result.value();
      Logger().info(
          "Gallery thumbnail repair finished. context=scan_directory, candidates={}, missing={}, "
          "repaired={}, failed={}, skipped_missing_sources={}",
          stats.candidate_hashes, stats.missing_thumbnails, stats.repaired_thumbnails,
          stats.failed_repairs, stats.skipped_missing_sources);
    }
  }

  // 退出已开始时不再注册新的 watcher，避免与 shutdown_watchers 交错。
  if (stop_token.stop_requested()) {
    return std::unexpected("Asset scan cancelled");
  }

  auto watcher_result = watcher::register_watcher_for_directory(
      app_state, std::filesystem::path(options.directory), options);
  if (!watcher_result) {
    // 扫描已经成功，监听失败这里只记日志，不中断流程。
    Logger().warn("Failed to ensure watcher for '{}': {}", options.directory,
                  watcher_result.error());
    return result;
  }

  auto start_result = watcher::start_watcher_for_directory(
      app_state, std::filesystem::path(options.directory), false);
  if (!start_result) {
    Logger().warn("Failed to start watcher for '{}': {}", options.directory, start_result.error());
  }

  // 将显式扫描产生的真实文件/目录变化统一分发到已注册的根目录扩展回调。
  if (!stop_token.stop_requested()) {
    auto dispatch_result = watcher::dispatch_manual_scan_result(app_state, result);
    if (!dispatch_result) {
      Logger().warn("Failed to dispatch explicit scan changes for '{}': {}", options.directory,
                    dispatch_result.error());
    }
  }

  return result;
}

auto scan_directory_async(core::AppState& app_state, ScanOptions options)
    -> asio::awaitable<std::expected<ScanResult, std::string>> {
  co_return co_await core::async::await_callback<std::expected<ScanResult, std::string>>(
      [&app_state, options = std::move(options)](auto complete) mutable {
        const auto target_directory = std::filesystem::path(options.directory);
        auto enqueued = watcher::enqueue_explicit_scan(
            app_state, target_directory,
            [&app_state, options = std::move(options), complete](bool cancelled) mutable {
              if (cancelled) {
                complete(std::unexpected("Asset scan cancelled"));
                return;
              }
              auto scan_result = run_scan_directory_noexcept(app_state, options);
              if (scan_result) {
                const auto& result = scan_result.value();
                if (!result.changes.empty() || !result.created_folders.empty() ||
                    result.new_items > 0 || result.updated_items > 0 || result.missing_items > 0) {
                  core::rpc::notification_hub::send_notification(app_state, "gallery.changed");
                }
              }
              complete(std::move(scan_result));
            });

        if (!enqueued) {
          complete(std::unexpected(enqueued.error()));
        }
      });
}

auto start_scan_task(core::AppState& app_state, ScanTaskRequest request)
    -> std::expected<std::string, ScanTaskStartError> {
  if (!app_state.gallery) {
    return std::unexpected(ScanTaskStartError{.already_running = false,
                                              .message = "Gallery state is not initialized"});
  }

  const auto task_type = request.task_type.empty() ? std::string("gallery.scanDirectory")
                                                   : std::move(request.task_type);
  const auto error_prefix = request.error_prefix.empty() ? std::string("Asset scan failed")
                                                         : std::move(request.error_prefix);

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
    if (app_state.gallery->shutdown_requested.load(std::memory_order_acquire)) {
      return std::unexpected(
          ScanTaskStartError{.already_running = false, .message = "Gallery is shutting down"});
    }
    if (!app_state.gallery->active_scan_task_types.insert(task_type).second) {
      return std::unexpected(ScanTaskStartError{
          .already_running = true, .message = "Another gallery scan task is already running"});
    }
  }

  // 在任务成功交接给编排队列前，任何提前返回或异常都必须释放对应类型的活跃标记。
  auto active_guard = wil::scope_exit([&app_state, task_type]() {
    std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
    app_state.gallery->active_scan_task_types.erase(task_type);
  });

  auto task_id = core::tasks::create_task(app_state, task_type, request.options.directory);
  if (task_id.empty()) {
    return std::unexpected(ScanTaskStartError{.already_running = false,
                                              .message = "Failed to create gallery scan task"});
  }

  const auto target_directory = std::filesystem::path(request.options.directory);
  auto enqueued = watcher::enqueue_explicit_scan(
      app_state, target_directory,
      [&app_state, task_id, task_type, options = std::move(request.options), error_prefix,
       post_scan_callback = std::move(request.post_scan_callback)](bool cancelled) mutable {
        auto release_active_type = [&app_state, &task_type]() {
          std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
          app_state.gallery->active_scan_task_types.erase(task_type);
        };
        auto clear_active = wil::scope_exit([&release_active_type] { release_active_type(); });

        if (cancelled) {
          release_active_type();
          clear_active.release();
          core::tasks::complete_task_failed(app_state, task_id,
                                            error_prefix + ": Asset scan cancelled");
          return;
        }

        core::tasks::mark_task_running(app_state, task_id);

        auto progress_callback = [&app_state, &task_id](const ScanProgress& progress) {
          core::tasks::TaskProgress task_progress{
              .stage = progress.stage,
              .current = progress.current,
              .total = progress.total,
              .percent = progress.percent,
              .message = progress.message,
          };
          core::tasks::update_task_progress(app_state, task_id, task_progress);
        };

        auto scan_result = run_scan_directory_noexcept(app_state, options, progress_callback);
        if (!scan_result) {
          auto error_message = error_prefix + ": " + scan_result.error();
          Logger().error("{}", error_message);
          release_active_type();
          clear_active.release();
          core::tasks::complete_task_failed(app_state, task_id, error_message);
          return;
        }

        const auto& result = scan_result.value();
        core::tasks::update_task_progress(
            app_state, task_id,
            core::tasks::TaskProgress{
                .stage = "completed",
                .current = result.total_files,
                .total = result.total_files,
                .percent = 100.0,
                .message =
                    std::format("Scanned {}, new {}, updated {}, missing {}", result.total_files,
                                result.new_items, result.updated_items, result.missing_items),
            });

        // 在对外公布任务终态前释放防重标记，避免前端收到完成后立即发起下一次扫描被误拒。
        release_active_type();
        clear_active.release();
        core::tasks::complete_task_success(app_state, task_id);
        core::rpc::notification_hub::send_notification(app_state, "gallery.changed");

        if (post_scan_callback) {
          try {
            post_scan_callback(result);
          } catch (const std::exception& e) {
            Logger().error("Gallery post_scan_callback failed: {}", e.what());
          } catch (...) {
            Logger().error("Gallery post_scan_callback failed with unknown error");
          }
        }
      });

  if (!enqueued) {
    core::tasks::complete_task_failed(app_state, task_id, error_prefix + ": " + enqueued.error());
    return std::unexpected(
        ScanTaskStartError{.already_running = false, .message = enqueued.error()});
  }

  active_guard.release();
  return task_id;
}

auto index_created_file(core::AppState& app_state, const std::filesystem::path& path)
    -> std::expected<ScanResult, std::string> {
  auto normalized = utils::path::NormalizePath(path);
  if (!normalized) return std::unexpected(normalized.error());

  std::error_code ec;
  const bool exists = std::filesystem::exists(*normalized, ec);
  if (ec) return std::unexpected("Failed to inspect created file: " + ec.message());
  if (!exists) return ScanResult{};

  // 新输出子目录可能尚未被 watcher 物化；沿祖先寻找已有图库归属，不能另建根。
  std::optional<Folder> ancestor;
  for (auto parent = normalized->parent_path(); !parent.empty();) {
    auto found = folder::repository::get_folder_by_path(app_state, parent.string());
    if (!found) return std::unexpected(found.error());
    if (found->has_value()) {
      ancestor = std::move(found->value());
      break;
    }
    auto next = parent.parent_path();
    if (next == parent) break;
    parent = std::move(next);
  }
  if (!ancestor) return ScanResult{};
  auto root_id = ignore::service::resolve_root_folder_id(app_state, ancestor->id);
  if (!root_id) return std::unexpected(root_id.error());
  auto root = folder::repository::get_folder_by_id(app_state, *root_id);
  if (!root) return std::unexpected(root.error());
  if (!root->has_value()) return std::unexpected("Gallery root no longer exists");
  const auto root_path = std::filesystem::path(root->value().path);
  auto rules = ignore::service::load_ignore_rules(app_state, *root_id);
  if (!rules) return std::unexpected(rules.error());
  if (!scanner::common::is_supported_file(*normalized,
                                          scanner::common::default_supported_extensions()) ||
      ignore::service::apply_ignore_rules(*normalized, root_path, *rules))
    return ScanResult{};

  auto paths = folder::service::extract_unique_folder_paths({*normalized}, root_path);
  auto folders = folder::service::batch_create_folders_for_paths(app_state, paths);
  if (!folders) return std::unexpected(folders.error());
  auto indexed = scanner::upsert_created_file(
      app_state, folders->folder_ids_by_path.at(normalized->parent_path().string()), *normalized);
  if (!indexed) {
    // 目录事务已提交，资产失败不能吞掉实际创建的目录事实。
    ScanResult result;
    result.created_folders = std::move(folders->created_folders);
    result.errors.push_back(indexed.error());
    return result;
  }
  indexed->created_folders = std::move(folders->created_folders);
  return indexed;
}

auto publish_scan_result(core::AppState& app_state, const ScanResult& result)
    -> std::expected<void, std::string> {
  if (result.changes.empty() && result.created_folders.empty()) return {};
  auto dispatched = watcher::dispatch_manual_scan_result(app_state, result);
  core::rpc::notification_hub::send_notification(app_state, "gallery.changed");
  return dispatched;
}

auto complete_created_file_operation(core::AppState& app_state, const std::filesystem::path& path)
    -> std::expected<void, std::string> {
  std::expected<ScanResult, std::string> indexed;
  {
    auto complete = wil::scope_exit([&] {
      auto result = watcher::complete_manual_file_system_ignore(app_state, path, path);
      if (!result)
        Logger().warn("Failed to complete created file watcher ignore '{}': {}", path.string(),
                      result.error());
    });
    indexed = index_created_file(app_state, path);
  }
  if (!indexed) return std::unexpected(indexed.error());
  auto published = publish_scan_result(app_state, *indexed);
  if (!published) return published;
  if (!indexed->errors.empty()) return std::unexpected(indexed->errors.front());
  return {};
}

// 清理已经没有任何资产引用的缩略图文件。
auto cleanup_thumbnails(core::AppState& app_state) -> std::expected<OperationResult, std::string> {
  try {
    auto cleanup_result = asset::thumbnail::cleanup_orphaned_thumbnails(app_state);

    OperationResult result;
    if (cleanup_result) {
      result.success = true;
      result.message = std::format("Cleaned up {} orphaned thumbnails", cleanup_result.value());
      result.affected_count = cleanup_result.value();
      Logger().info("Thumbnail cleanup completed: {} files removed", cleanup_result.value());
    } else {
      result.success = false;
      result.message = "Failed to cleanup thumbnails: " + cleanup_result.error();
      result.affected_count = 0;
    }

    return result;

  } catch (const std::exception& e) {
    return std::unexpected("Exception in cleanup_thumbnails: " + std::string(e.what()));
  }
}

// ============= 统计和信息 =============

// 汇总缩略图目录的文件数量、占用空间和异常状态。
auto get_thumbnail_stats(core::AppState& app_state) -> std::expected<std::string, std::string> {
  try {
    auto stats_result = asset::thumbnail::get_thumbnail_stats(app_state);
    if (!stats_result) {
      return std::unexpected(stats_result.error());
    }

    auto stats = stats_result.value();

    std::string formatted_stats = std::format(
        "Thumbnail Statistics:\\n"
        "Directory: {}\\n"
        "Total Thumbnails: {}\\n"
        "Total Size: {} bytes\\n"
        "Orphaned Thumbnails: {}\\n"
        "Corrupted Thumbnails: {}",
        stats.thumbnails_directory, stats.total_thumbnails, stats.total_size,
        stats.orphaned_thumbnails, stats.corrupted_thumbnails);

    return formatted_stats;

  } catch (const std::exception& e) {
    return std::unexpected("Exception in get_thumbnail_stats: " + std::string(e.what()));
  }
}

}  // namespace features::gallery
