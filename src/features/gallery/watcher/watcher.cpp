#include "features/gallery/watcher/watcher.hpp"

#include "vendor/std.hpp"

#include "vendor/wil.hpp"
#include "vendor/windows.hpp"

#include "core/state/app_state.hpp"
#include "features/gallery/asset/repository.hpp"
#include "features/gallery/asset/thumbnail.hpp"
#include "features/gallery/folder/repository.hpp"
#include "features/gallery/recovery/service.hpp"
#include "features/gallery/root_availability.hpp"
#include "features/gallery/state.hpp"
#include "features/gallery/types.hpp"
#include "features/gallery/watcher/notify.hpp"
#include "features/gallery/watcher/sync.hpp"
#include "utils/logger/logger.hpp"
#include "utils/path/path.hpp"

namespace features::gallery::watcher {

// 应用主动文件系统操作结束后额外缓冲一段时间，吸收“晚到”的通知。
constexpr std::chrono::milliseconds kManualFileSystemIgnoreGracePeriod{3000};

auto is_shutdown_requested(const core::AppState& app_state) -> bool {
  return app_state.gallery && app_state.gallery->shutdown_requested.load(std::memory_order_acquire);
}

struct ManualFileSystemIgnorePath {
  std::filesystem::path normalized_path;
  std::wstring comparison_key;
};

// begin/complete 必须使用同一组规范路径；源和目标相同时只登记一次。
auto normalize_manual_file_system_ignore_paths(const std::filesystem::path& source_path,
                                               const std::filesystem::path& destination_path)
    -> std::expected<std::vector<ManualFileSystemIgnorePath>, std::string> {
  std::vector<ManualFileSystemIgnorePath> paths;
  paths.reserve(2);
  std::unordered_set<std::wstring> seen_keys;
  seen_keys.reserve(2);

  for (const auto& path : {source_path, destination_path}) {
    auto normalized_result = utils::path::NormalizePath(path);
    if (!normalized_result) {
      return std::unexpected("Failed to normalize ignore path: " + normalized_result.error());
    }

    auto comparison_key = utils::path::NormalizeForComparison(normalized_result.value());
    if (!seen_keys.insert(comparison_key).second) {
      continue;
    }
    paths.push_back(ManualFileSystemIgnorePath{
        .normalized_path = std::move(normalized_result.value()),
        .comparison_key = std::move(comparison_key),
    });
  }
  return paths;
}

// 清理已经离开 in-flight 且超过缓冲期的手动操作路径。
auto cleanup_expired_manual_file_system_ignores(core::AppState& app_state) -> void {
  auto now = std::chrono::steady_clock::now();
  std::erase_if(app_state.gallery->manual_file_system_ignore_paths, [now](const auto& pair) {
    const auto& entry = pair.second;
    return entry.in_flight_count <= 0 && entry.ignore_until <= now;
  });
}

// 保存已经成功应用的启动恢复边界，作为下次启动重放 USN 的保守起点。
auto persist_startup_recovery_plan(core::AppState& app_state,
                                   const features::gallery::recovery::StartupRecoveryPlan& plan)
    -> void {
  // 非 NTFS/无 Journal 的计划没有可恢复边界，继续依赖下次全量扫描。
  if (plan.root_path.empty() || plan.volume_identity.empty() || plan.rule_fingerprint.empty() ||
      !plan.journal_id.has_value() || !plan.checkpoint_usn.has_value()) {
    return;
  }

  features::gallery::recovery::WatchRootRecoveryState recovery_state{
      .root_path = plan.root_path,
      .volume_identity = plan.volume_identity,
      .journal_id = plan.journal_id,
      .checkpoint_usn = plan.checkpoint_usn,
      .rule_fingerprint = plan.rule_fingerprint,
  };
  auto persist_result =
      features::gallery::recovery::service::persist_recovery_state(app_state, recovery_state);
  if (!persist_result) {
    Logger().warn("Failed to persist startup recovery checkpoint for '{}': {}", plan.root_path,
                  persist_result.error());
  }
}

// 在已持有 watcher_sync_mutex 时按需启动 Gallery 唯一的同步编排线程。
auto start_sync_coordinator_locked(core::AppState& app_state) -> std::expected<bool, std::string> {
  if (is_shutdown_requested(app_state)) {
    return std::unexpected("Gallery is shutting down");
  }
  if (app_state.gallery->watcher_sync_thread.joinable()) {
    return false;
  }

  try {
    // 编排线程不占用 WorkerPool，扫描内部的叶子任务仍由 WorkerPool 处理。
    app_state.gallery->watcher_sync_thread = std::jthread([&app_state](std::stop_token stop_token) {
      sync::run_sync_coordinator(app_state, stop_token);
    });
  } catch (const std::exception& e) {
    return std::unexpected("Failed to start gallery sync coordinator: " + std::string(e.what()));
  }
  return true;
}

// 启动 Gallery 唯一的同步编排线程。
auto start_sync_coordinator_if_needed(core::AppState& app_state)
    -> std::expected<bool, std::string> {
  if (is_shutdown_requested(app_state)) {
    return std::unexpected("Gallery is shutting down");
  }

  std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
  // 等锁期间可能已进入 shutdown，锁内重查阻止线程被重新创建。
  return start_sync_coordinator_locked(app_state);
}

// 停止 Gallery 全局同步编排线程，并打断无任务时的条件等待。
auto stop_sync_coordinator(core::AppState& app_state) -> void {
  std::jthread coordinator_thread;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
    if (!app_state.gallery->watcher_sync_thread.joinable()) {
      return;
    }
    // 锁内移出线程所有权，后续 join 不再与启动入口并发读写同一 jthread。
    app_state.gallery->watcher_sync_thread.request_stop();
    coordinator_thread = std::move(app_state.gallery->watcher_sync_thread);
  }

  app_state.gallery->watcher_sync_condition.notify_all();
  coordinator_thread.join();
}

// 在已独占监听生命周期锁时停止该 root 的目录读取线程。
auto stop_watch_thread(FolderWatcherState& watcher) -> void {
  // 先关闭该 root 的事件接收与同步入口。
  watcher.stop_requested.store(true, std::memory_order_release);

  // 取消阻塞中的目录读取，让监听线程无需等待下一条文件事件即可退出。
  if (watcher.watch_thread.joinable()) {
    watcher.watch_thread.request_stop();

    auto raw_handle = watcher.directory_handle.load(std::memory_order_acquire);
    auto* directory_handle = static_cast<HANDLE>(raw_handle);
    if (directory_handle && directory_handle != INVALID_HANDLE_VALUE) {
      CancelIoEx(directory_handle, nullptr);
    }

    // join 后该 root 不会再产生新的待处理事实。
    watcher.watch_thread.join();
  }
}

// 停止指定 watcher：关闭监听后等待该 root 当前同步退出。
auto stop_watcher(FolderWatcherState& watcher) -> void {
  {
    std::unique_lock<std::mutex> lifecycle_lock(watcher.watch_lifecycle_mutex);
    stop_watch_thread(watcher);
  }
  // 启动恢复和全局编排线程都共享此锁，离开后状态才可销毁。
  std::lock_guard<std::mutex> execution_lock(watcher.sync_execution_mutex);
}

// 在调用方持有监听生命周期锁时启动该 root 的目录读取线程。
auto start_watch_thread_if_needed(core::AppState& app_state, const std::string& watcher_key,
                                  FolderWatcherState& watcher, bool bootstrap_full_scan)
    -> std::expected<bool, std::string> {
  if (watcher.removal_in_progress.load(std::memory_order_acquire)) {
    return std::unexpected("Watcher is stopping for root directory: " + watcher_key);
  }
  if (watcher.watch_thread.joinable()) {
    // 同一 root 只能拥有一条目录监听线程。
    return false;
  }

  watcher.stop_requested.store(false, std::memory_order_release);

  try {
    // 全局编排器已由上层先行启动，此处只产生目录事件。
    watcher.watch_thread = std::jthread([&app_state, watcher_key](std::stop_token stop_token) {
      notify::run_watch_loop(app_state, watcher_key, stop_token);
    });
  } catch (const std::exception& e) {
    stop_watch_thread(watcher);
    return std::unexpected("Failed to start watcher thread: " + std::string(e.what()));
  }

  if (bootstrap_full_scan) {
    // 首次启动通过同一调度入口请求全量对账，不额外创建扫描任务。
    sync::request_full_rescan(app_state, watcher);
  }

  return true;
}

// Gallery root 的运行时 key 只做 lexical 规范化，不解析 symlink/网络路径。
auto normalize_root_directory(const std::filesystem::path& root_directory)
    -> std::expected<std::filesystem::path, std::string> {
  auto normalized_result = utils::path::NormalizePath(root_directory);
  if (!normalized_result) {
    return std::unexpected("Failed to normalize root directory: " + normalized_result.error());
  }

  return normalized_result.value();
}

auto validate_root_directory_accessible(const std::filesystem::path& root_directory)
    -> std::expected<void, std::string> {
  if (!std::filesystem::exists(root_directory)) {
    return std::unexpected("Root directory does not exist: " + root_directory.string());
  }
  if (!std::filesystem::is_directory(root_directory)) {
    return std::unexpected("Root path is not a directory: " + root_directory.string());
  }

  return {};
}

// 注册一个根目录 watcher；若已存在则更新扫描参数。
auto register_watcher_for_directory(core::AppState& app_state,
                                    const std::filesystem::path& root_directory,
                                    const std::optional<ScanOptions>& scan_options)
    -> std::expected<void, std::string> {
  // shutdown 开始后不再接受新 watcher，避免清空 watcher 表后又被并发写回。
  if (is_shutdown_requested(app_state)) {
    return std::unexpected("Gallery shutdown has been requested");
  }

  auto normalized_result = normalize_root_directory(root_directory);
  if (!normalized_result) {
    return std::unexpected(normalized_result.error());
  }
  auto normalized_root = normalized_result.value();
  auto key = normalized_root.string();

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    // 与 shutdown_watchers 使用同一把锁，再检查一次以关闭检查与插入之间的竞态窗口。
    if (is_shutdown_requested(app_state)) {
      return std::unexpected("Gallery shutdown has been requested");
    }

    // FolderWatcherState 含 mutex，必须在节点容器中原地构造，不能先创建再移动。
    auto [it, watcher_created] = app_state.gallery->folder_watchers.try_emplace(key);
    auto& watcher = it->second;
    if (watcher.removal_in_progress.load(std::memory_order_acquire)) {
      return std::unexpected("Watcher is stopping for root directory: " + key);
    }
    if (watcher_created) {
      watcher.root_path = normalized_root;
    }

    if (watcher_created || scan_options.has_value()) {
      sync::update_watcher_scan_options(watcher, scan_options);
    }
  }

  return {};
}

// 为已注册的根目录 watcher 设置扫描完成回调。
auto set_post_scan_callback_for_directory(core::AppState& app_state,
                                          const std::filesystem::path& root_directory,
                                          std::function<void(const ScanResult&)> post_scan_callback)
    -> std::expected<void, std::string> {
  auto normalized_result = normalize_root_directory(root_directory);
  if (!normalized_result) {
    return std::unexpected(normalized_result.error());
  }

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    auto it = app_state.gallery->folder_watchers.find(normalized_result->string());
    if (it == app_state.gallery->folder_watchers.end()) {
      return std::unexpected("Watcher is not registered for root directory: " +
                             normalized_result->string());
    }
    if (it->second.removal_in_progress.load(std::memory_order_acquire)) {
      return std::unexpected("Watcher is stopping for root directory: " +
                             normalized_result->string());
    }
    sync::update_post_scan_callback(it->second, std::move(post_scan_callback));
  }
  return {};
}

// 启动一个已注册的根目录 watcher。
auto start_watcher_for_directory(core::AppState& app_state,
                                 const std::filesystem::path& root_directory,
                                 bool bootstrap_full_scan) -> std::expected<void, std::string> {
  auto normalized_result = normalize_root_directory(root_directory);
  if (!normalized_result) {
    return std::unexpected(normalized_result.error());
  }

  if (features::gallery::root_availability::is_remote_unreachable(app_state,
                                                                  normalized_result.value())) {
    return std::unexpected("Remote root is unavailable: " + normalized_result->string());
  }

  FolderWatcherState* watcher = nullptr;
  std::unique_lock<std::mutex> lifecycle_lock;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    auto it = app_state.gallery->folder_watchers.find(normalized_result->string());
    if (it == app_state.gallery->folder_watchers.end()) {
      return std::unexpected("Watcher is not registered for root directory: " +
                             normalized_result->string());
    }
    watcher = &it->second;
    if (watcher->removal_in_progress.load(std::memory_order_acquire)) {
      return std::unexpected("Watcher is stopping for root directory: " +
                             normalized_result->string());
    }
    // 监听生命周期锁跨过查找与启动，删除只能在本次更新结束后继续。
    lifecycle_lock = std::unique_lock<std::mutex>(watcher->watch_lifecycle_mutex);
  }

  // 消费者必须先于目录事件生产者存在。
  auto coordinator_result = start_sync_coordinator_if_needed(app_state);
  if (!coordinator_result) {
    return std::unexpected(coordinator_result.error());
  }

  auto start_result = start_watch_thread_if_needed(app_state, normalized_result->string(), *watcher,
                                                   bootstrap_full_scan);
  if (!start_result) {
    return std::unexpected(start_result.error());
  }

  return {};
}

auto paths_overlap(const std::filesystem::path& lhs, const std::filesystem::path& rhs) -> bool {
  if (lhs.empty() || rhs.empty()) {
    return false;
  }
  return utils::path::IsPathWithinBase(lhs, rhs) || utils::path::IsPathWithinBase(rhs, lhs);
}

// 取消排队中与该目录重叠的显式扫描，并等待正在执行的相关显式扫描结束。
auto cancel_explicit_scans_for_directory(core::AppState& app_state,
                                         const std::filesystem::path& root_path) -> void {
  if (!app_state.gallery) {
    return;
  }

  std::vector<ExplicitScanJob> cancelled_jobs;
  {
    std::unique_lock<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
    std::deque<ExplicitScanJob> remaining_jobs;
    while (!app_state.gallery->pending_explicit_scans.empty()) {
      auto job = std::move(app_state.gallery->pending_explicit_scans.front());
      app_state.gallery->pending_explicit_scans.pop_front();
      if (paths_overlap(job.target_directory, root_path)) {
        cancelled_jobs.push_back(std::move(job));
      } else {
        remaining_jobs.push_back(std::move(job));
      }
    }
    app_state.gallery->pending_explicit_scans = std::move(remaining_jobs);

    // 若编排线程正在执行该目录的显式扫描，等待其收尾后再允许调用方删除数据库索引。
    app_state.gallery->watcher_sync_condition.wait(lock, [&app_state, &root_path] {
      return !app_state.gallery->active_explicit_scan_directory.has_value() ||
             !paths_overlap(*app_state.gallery->active_explicit_scan_directory, root_path);
    });
  }

  for (auto& job : cancelled_jobs) {
    if (!job.execute) {
      continue;
    }
    try {
      job.execute(true);
    } catch (const std::exception& e) {
      Logger().error("Gallery explicit scan cancel handler failed on removal: {}", e.what());
    } catch (...) {
      Logger().error("Gallery explicit scan cancel handler failed on removal with unknown error");
    }
  }
}

// 从程序缓存中移除对应目录的监听器并停止后台线程
auto remove_watcher_for_directory(core::AppState& app_state,
                                  const std::filesystem::path& root_directory)
    -> std::expected<bool, std::string> {
  auto normalized_result = normalize_root_directory(root_directory);
  if (!normalized_result) {
    return std::unexpected("Failed to normalize root directory: " + normalized_result.error());
  }

  auto normalized_root = normalized_result.value();
  auto key = normalized_root.string();
  FolderWatcherState* watcher = nullptr;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    auto it = app_state.gallery->folder_watchers.find(key);
    if (it == app_state.gallery->folder_watchers.end() ||
        it->second.removal_in_progress.load(std::memory_order_acquire)) {
      watcher = nullptr;
    } else {
      // 先在注册表中标记停止，阻止同 key 被重新配置或启动；对象保留到线程全部退出。
      it->second.removal_in_progress.store(true, std::memory_order_release);
      it->second.stop_requested.store(true, std::memory_order_release);
      watcher = &it->second;
    }
  }

  if (!watcher) {
    // 即使 watcher 尚未注册或已在移除，也先清理可能排队中的同目录显式扫描，防止删库后被重建。
    cancel_explicit_scans_for_directory(app_state, normalized_root);
    return false;
  }

  stop_watcher(*watcher);
  cancel_explicit_scans_for_directory(app_state, normalized_root);

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    auto it = app_state.gallery->folder_watchers.find(key);
    if (it != app_state.gallery->folder_watchers.end() && &it->second == watcher) {
      app_state.gallery->folder_watchers.erase(it);
    }
  }
  Logger().info("Gallery watcher removed: {}", key);
  return true;
}

// 在应用启动时，从数据库的文件夹列表中恢复所有的监听器配置
auto restore_watchers_from_db(core::AppState& app_state) -> std::expected<void, std::string> {
  auto folders_result = features::gallery::folder::repository::list_all_folders(app_state);
  if (!folders_result) {
    return std::unexpected("Failed to query folders for watcher restore: " +
                           folders_result.error());
  }

  size_t restored_count = 0;
  for (const auto& folder : folders_result.value()) {
    // 只恢复根目录；子目录已经会被递归监听到。
    if (folder.parent_id.has_value()) {
      continue;
    }

    auto register_result =
        register_watcher_for_directory(app_state, std::filesystem::path(folder.path));
    if (!register_result) {
      Logger().warn("Skip watcher restore for '{}': {}", folder.path, register_result.error());
      continue;
    }

    restored_count++;
  }

  Logger().info("Gallery watcher registrations restored: {}", restored_count);
  return {};
}

// 启动所有已经纳入管理的（注册过的）监听器任务
auto start_registered_watchers(core::AppState& app_state) -> std::expected<void, std::string> {
  if (is_shutdown_requested(app_state)) {
    Logger().info("Skip gallery watcher startup recovery: shutdown has been requested");
    return {};
  }

  std::vector<std::string> watcher_keys;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    watcher_keys.reserve(app_state.gallery->folder_watchers.size());
    for (const auto& [key, _] : app_state.gallery->folder_watchers) {
      watcher_keys.push_back(key);
    }
  }

  if (!watcher_keys.empty()) {
    // 先建立唯一消费者，再逐个启动 root 监听线程。
    auto coordinator_result = start_sync_coordinator_if_needed(app_state);
    if (!coordinator_result) {
      return std::unexpected(coordinator_result.error());
    }
  }

  size_t started_count = 0;
  std::optional<std::string> first_error;

  // 公共 helper：启动 watcher 线程并统一处理计数和错误记录。
  auto try_start_watcher = [&](const std::string& key, FolderWatcherState& watcher) -> bool {
    if (is_shutdown_requested(app_state)) {
      Logger().info("Skip watcher start for '{}': shutdown has been requested",
                    watcher.root_path.string());
      return false;
    }

    auto validate_result = validate_root_directory_accessible(watcher.root_path);
    if (!validate_result) {
      Logger().warn("Skip watcher start for unreachable root '{}': {}", watcher.root_path.string(),
                    validate_result.error());
      if (!first_error.has_value()) {
        first_error = validate_result.error();
      }
      return false;
    }

    auto result = start_watch_thread_if_needed(app_state, key, watcher, false);
    if (!result) {
      Logger().warn("Skip watcher start for '{}': {}", watcher.root_path.string(), result.error());
      if (!first_error.has_value()) {
        first_error = result.error();
      }
      return false;
    }
    if (result.value()) {
      started_count++;
    }
    return true;
  };

  for (const auto& watcher_key : watcher_keys) {
    if (is_shutdown_requested(app_state)) {
      Logger().info("Stop gallery watcher startup recovery: shutdown has been requested");
      break;
    }

    FolderWatcherState* watcher_ptr = nullptr;
    std::unique_lock<std::mutex> lifecycle_lock;
    {
      std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
      auto it = app_state.gallery->folder_watchers.find(watcher_key);
      if (it == app_state.gallery->folder_watchers.end() ||
          it->second.removal_in_progress.load(std::memory_order_acquire)) {
        continue;
      }
      watcher_ptr = &it->second;
      // 监听生命周期锁跨过查找与线程启动，删除无法在此期间销毁状态。
      lifecycle_lock = std::unique_lock<std::mutex>(watcher_ptr->watch_lifecycle_mutex);
    }
    auto& watcher = *watcher_ptr;

    if (features::gallery::root_availability::is_remote_unreachable(app_state, watcher.root_path)) {
      Logger().warn("Skip gallery startup recovery for unavailable remote root '{}'",
                    watcher.root_path.string());
      continue;
    }

    // 注册表锁已经释放，再取得长操作执行锁，避免与扫描回调形成反向锁序。
    std::unique_lock<std::mutex> execution_lock(watcher.sync_execution_mutex);

    // 先暂停实时队列消费并启动监听，让恢复期间的新事件只入队、不抢跑数据库同步。
    sync::begin_startup_recovery(watcher);
    [[maybe_unused]] auto recovery_gate = wil::scope_exit(
        [&app_state, &watcher] { sync::finish_startup_recovery(app_state, watcher); });
    if (!try_start_watcher(watcher_key, watcher)) {
      continue;
    }
    lifecycle_lock.unlock();

    // 实时监听建立后再划定 USN 边界：离线计划负责边界之前，pending 队列负责边界之后。
    auto recovery_plan_result = features::gallery::recovery::service::prepare_startup_recovery(
        app_state, watcher.root_path, sync::get_watcher_scan_options(watcher));
    if (!recovery_plan_result) {
      Logger().warn("Startup recovery decision failed for '{}': {}. Falling back to full scan.",
                    watcher.root_path.string(), recovery_plan_result.error());
      auto startup_full_scan_result = sync::run_startup_full_rescan(app_state, watcher);
      if (!startup_full_scan_result) {
        Logger().warn("Startup full scan failed for '{}': {}", watcher.root_path.string(),
                      startup_full_scan_result.error());
      }
      continue;
    }

    const auto& plan = recovery_plan_result.value();

    if (plan.mode == features::gallery::recovery::StartupRecoveryMode::UsnJournal) {
      Logger().info("Gallery startup recovery for '{}': mode=usn, reason={}, changes={}",
                    watcher.root_path.string(), plan.reason, plan.changes.size());

      if (!plan.changes.empty()) {
        auto recovery_apply_result =
            sync::apply_offline_scan_changes(app_state, watcher, plan.changes);
        if (!recovery_apply_result) {
          Logger().warn("USN recovery apply failed for '{}': {}. Falling back to full scan.",
                        watcher.root_path.string(), recovery_apply_result.error());
          auto startup_full_scan_result = sync::run_startup_full_rescan(app_state, watcher);
          if (!startup_full_scan_result) {
            Logger().warn("Startup full scan failed for '{}': {}", watcher.root_path.string(),
                          startup_full_scan_result.error());
          } else {
            // 全量已覆盖计划边界；之后的事件即使本次实时处理，下次启动仍允许安全重放。
            persist_startup_recovery_plan(app_state, plan);
          }
          continue;
        }
        sync::dispatch_scan_result(app_state, watcher, recovery_apply_result.value(),
                                   "startup_usn");
      }

      // 只推进到已成功应用的计划边界，不把恢复期间的实时事件误标为已处理。
      persist_startup_recovery_plan(app_state, plan);
      continue;
    }

    Logger().info("Gallery startup recovery for '{}': mode=full_scan, reason={}",
                  watcher.root_path.string(), plan.reason);

    auto startup_full_scan_result = sync::run_startup_full_rescan(app_state, watcher);
    if (!startup_full_scan_result) {
      Logger().warn("Startup full scan failed for '{}': {}", watcher.root_path.string(),
                    startup_full_scan_result.error());
    } else {
      // 全量扫描建立了当前基线，保存扫描开始前取得的边界，后续变化仍可安全重放。
      persist_startup_recovery_plan(app_state, plan);
    }
  }

  // 退出阶段不再启动全局缩略图对账，让启动恢复任务尽快结束。
  if (is_shutdown_requested(app_state)) {
    Logger().info("Stop gallery watcher startup recovery before thumbnail reconcile");
    return {};
  }

  // 仅在所有 root 的启动恢复都完成或尝试完成后回收超过 30 天的 missing 资产。
  constexpr auto kMissingRetention = std::chrono::days(30);
  const auto cutoff_millis =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch() - kMissingRetention)
          .count();
  auto purge_result =
      features::gallery::asset::repository::purge_expired_missing_assets(app_state, cutoff_millis);
  if (!purge_result) {
    Logger().warn("Gallery startup missing asset purge failed: {}", purge_result.error());
  } else if (purge_result.value() > 0) {
    Logger().info("Gallery startup purged {} assets missing for over 30 days",
                  purge_result.value());
  }

  // 回收之后统一做一次全局缩略图缓存对账：补 present 资产、删已无引用的 orphan。
  auto thumbnail_reconcile_result = features::gallery::asset::thumbnail::reconcile_thumbnail_cache(
      app_state, kDefaultThumbnailShortEdge);
  if (!thumbnail_reconcile_result) {
    Logger().warn("Gallery startup thumbnail cache reconcile failed: {}",
                  thumbnail_reconcile_result.error());
  } else {
    const auto& stats = thumbnail_reconcile_result.value();
    Logger().info(
        "Gallery startup thumbnail cache reconcile finished. expected={}, existing={}, "
        "missing={}, repaired={}, orphaned={}, deleted_orphans={}, failed_repairs={}, "
        "failed_orphan_deletions={}, skipped_missing_sources={}",
        stats.expected_hashes, stats.existing_thumbnails, stats.missing_thumbnails,
        stats.repaired_thumbnails, stats.orphaned_thumbnails, stats.deleted_orphaned_thumbnails,
        stats.failed_repairs, stats.failed_orphan_deletions, stats.skipped_missing_sources);
  }

  Logger().info("Gallery watchers started: {} / {}", started_count, watcher_keys.size());
  if (first_error.has_value()) {
    return std::unexpected(first_error.value());
  }
  return {};
}

// 在真实磁盘操作前登记源/目标路径，防止 watcher 重复应用同一事实。
auto begin_manual_file_system_ignore(core::AppState& app_state,
                                     const std::filesystem::path& source_path,
                                     const std::filesystem::path& destination_path)
    -> std::expected<void, std::string> {
  auto paths_result = normalize_manual_file_system_ignore_paths(source_path, destination_path);
  if (!paths_result) {
    return std::unexpected(paths_result.error());
  }
  auto paths = std::move(paths_result.value());

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->manual_file_system_ignore_mutex);
    cleanup_expired_manual_file_system_ignores(app_state);
    const auto now = std::chrono::steady_clock::now();
    for (const auto& path : paths) {
      // in_flight_count 允许多个并发操作命中同一路径，避免互相提前解除忽略。
      auto& entry = app_state.gallery->manual_file_system_ignore_paths[path.comparison_key];
      entry.in_flight_count += 1;
      if (entry.ignore_until < now + kManualFileSystemIgnoreGracePeriod) {
        entry.ignore_until = now + kManualFileSystemIgnoreGracePeriod;
      }
    }
  }

  // ignore 已经生效后再清除旧队列；清理期间到达的新通知会在入口被过滤。
  std::lock_guard<std::mutex> watcher_lock(app_state.gallery->folder_watchers_mutex);
  for (auto& [_, watcher] : app_state.gallery->folder_watchers) {
    std::lock_guard<std::mutex> pending_lock(watcher.pending_mutex);
    for (const auto& path : paths) {
      const auto normalized_path = path.normalized_path.string();
      watcher.pending_file_changes.erase(normalized_path);
      watcher.pending_stable_file_changes.erase(normalized_path);
    }
  }
  return {};
}

// 在磁盘与索引操作结束后退出 in-flight，但保留短缓冲过滤延迟通知。
auto complete_manual_file_system_ignore(core::AppState& app_state,
                                        const std::filesystem::path& source_path,
                                        const std::filesystem::path& destination_path)
    -> std::expected<void, std::string> {
  auto paths_result = normalize_manual_file_system_ignore_paths(source_path, destination_path);
  if (!paths_result) {
    return std::unexpected(paths_result.error());
  }

  std::lock_guard<std::mutex> lock(app_state.gallery->manual_file_system_ignore_mutex);
  cleanup_expired_manual_file_system_ignores(app_state);
  const auto now = std::chrono::steady_clock::now();

  for (const auto& path : paths_result.value()) {
    auto it = app_state.gallery->manual_file_system_ignore_paths.find(path.comparison_key);
    if (it == app_state.gallery->manual_file_system_ignore_paths.end()) {
      continue;
    }

    // 操作完成后并不立刻解除，保留短暂 grace 窗口来过滤延迟事件。
    it->second.in_flight_count = std::max(0, it->second.in_flight_count - 1);
    it->second.ignore_until = now + kManualFileSystemIgnoreGracePeriod;
  }
  cleanup_expired_manual_file_system_ignores(app_state);
  return {};
}

auto is_path_in_manual_file_system_ignore(core::AppState& app_state,
                                          const std::filesystem::path& path) -> bool {
  auto paths_result = normalize_manual_file_system_ignore_paths(path, path);
  if (!paths_result || paths_result->empty()) {
    return false;
  }

  std::lock_guard<std::mutex> lock(app_state.gallery->manual_file_system_ignore_mutex);
  cleanup_expired_manual_file_system_ignores(app_state);
  auto it =
      app_state.gallery->manual_file_system_ignore_paths.find(paths_result->front().comparison_key);
  if (it == app_state.gallery->manual_file_system_ignore_paths.end()) {
    return false;
  }

  const auto now = std::chrono::steady_clock::now();
  return it->second.in_flight_count > 0 || it->second.ignore_until > now;
}

auto dispatch_manual_scan_result(core::AppState& app_state, const ScanResult& scan_result)
    -> std::expected<void, std::string> {
  const auto& changes = scan_result.changes;
  if (changes.empty() && scan_result.created_folders.empty()) {
    return {};
  }

  struct ManualDispatchTarget {
    std::filesystem::path root_path;
    std::function<void(const ScanResult&)> post_scan_callback;
  };
  std::vector<ManualDispatchTarget> targets;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    targets.reserve(app_state.gallery->folder_watchers.size());
    for (auto& [_, watcher] : app_state.gallery->folder_watchers) {
      if (watcher.removal_in_progress.load(std::memory_order_acquire)) {
        continue;
      }
      // 锁内只复制分发所需事实，回调在锁外执行，避免携带 watcher 生命周期。
      std::lock_guard<std::mutex> pending_lock(watcher.pending_mutex);
      targets.push_back(ManualDispatchTarget{
          .root_path = watcher.root_path,
          .post_scan_callback = watcher.post_scan_callback,
      });
    }
  }

  if (targets.empty()) {
    return {};
  }

  Logger().info("Gallery manual scan change dispatch: incoming changes={}, watchers={}",
                changes.size(), targets.size());

  std::unordered_map<std::string, std::vector<ScanChange>> changes_by_watcher_root;
  changes_by_watcher_root.reserve(targets.size());

  for (const auto& change : changes) {
    auto changed_path_result = utils::path::NormalizePath(std::filesystem::path(change.path));
    if (!changed_path_result) {
      return std::unexpected("Failed to normalize manual scan change path '" + change.path +
                             "': " + changed_path_result.error());
    }

    bool matched = false;
    for (const auto& target : targets) {
      if (!utils::path::IsPathWithinBase(changed_path_result.value(), target.root_path)) {
        continue;
      }

      auto& bucket = changes_by_watcher_root[target.root_path.string()];
      bucket.push_back(ScanChange{
          .path = changed_path_result->string(),
          .action = change.action,
      });
      matched = true;
    }

    if (!matched) {
      Logger().debug("Skip manual scan change dispatch: '{}' does not belong to any watcher root",
                     changed_path_result->string());
    }
  }

  for (const auto& target : targets) {
    auto bucket_it = changes_by_watcher_root.find(target.root_path.string());
    ScanResult result;
    result.errors = scan_result.errors;
    result.scan_duration = "manual_dispatch";
    if (bucket_it != changes_by_watcher_root.end()) result.changes = std::move(bucket_it->second);
    for (const auto& folder : scan_result.created_folders) {
      if (utils::path::IsPathWithinBase(std::filesystem::path(folder.path), target.root_path))
        result.created_folders.push_back(folder);
    }
    if (result.changes.empty() && result.created_folders.empty()) continue;

    if (target.post_scan_callback) {
      Logger().info(
          "Gallery manual scan change dispatch: root='{}', changes={}, created_folders={}",
          target.root_path.string(), result.changes.size(), result.created_folders.size());
      target.post_scan_callback(result);
    }
  }

  return {};
}

// 在应用关闭时，优雅关闭所有的监听器线程和句柄资源
auto shutdown_watchers(core::AppState& app_state) -> void {
  std::vector<FolderWatcherState*> watchers;
  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    for (auto& [_, watcher] : app_state.gallery->folder_watchers) {
      watcher.removal_in_progress.store(true, std::memory_order_release);
      watcher.stop_requested.store(true, std::memory_order_release);
      watchers.push_back(&watcher);
    }
  }

  for (auto* watcher : watchers) {
    // 先停各 root 监听并等待已在执行的同步，避免退出阶段产生新任务。
    stop_watcher(*watcher);
  }

  // 所有 root 都已禁止调度，此时停止唯一的全局消费者。
  stop_sync_coordinator(app_state);

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->folder_watchers_mutex);
    app_state.gallery->folder_watchers.clear();
  }

  Logger().info("Gallery watchers stopped: {}", watchers.size());
}

auto enqueue_explicit_scan(core::AppState& app_state, const std::filesystem::path& target_directory,
                           std::move_only_function<void(bool cancelled)> job)
    -> std::expected<void, std::string> {
  if (!app_state.gallery) {
    return std::unexpected("Gallery state is not initialized");
  }
  if (!job) {
    return std::unexpected("Explicit scan job is empty");
  }

  std::filesystem::path normalized_target;
  if (!target_directory.empty()) {
    if (auto normalized = normalize_root_directory(target_directory); normalized) {
      normalized_target = std::move(normalized.value());
    }
  }

  {
    std::lock_guard<std::mutex> lock(app_state.gallery->watcher_sync_mutex);
    auto started = start_sync_coordinator_locked(app_state);
    if (!started) {
      return std::unexpected(started.error());
    }
    app_state.gallery->pending_explicit_scans.push_back(ExplicitScanJob{
        .target_directory = std::move(normalized_target),
        .execute = std::move(job),
    });
    ++app_state.gallery->watcher_sync_generation;
  }

  app_state.gallery->watcher_sync_condition.notify_all();
  return {};
}

}  // namespace features::gallery::watcher
