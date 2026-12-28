#include "utils/logger/logger.hpp"

#include "vendor/std.hpp"

#include "vendor/spdlog.hpp"

#include "core/build_config.hpp"
#include "utils/path/path.hpp"

namespace utils::logging::detail {

auto default_level() -> spdlog::level::level_enum {
  return core::build_config::is_debug_build() ? spdlog::level::trace : spdlog::level::info;
}

auto normalize_level_string(std::string_view level) -> std::string {
  std::string normalized;
  normalized.reserve(level.size());

  for (const auto ch : level) {
    if (!std::isspace(static_cast<unsigned char>(ch))) {
      normalized.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
  }

  return normalized;
}

auto parse_level(std::string_view level) -> std::expected<spdlog::level::level_enum, std::string> {
  const auto normalized = normalize_level_string(level);

  if (normalized.empty()) {
    return std::unexpected("Logger level is empty");
  }

  if (normalized == "TRACE") {
    return spdlog::level::trace;
  }
  if (normalized == "DEBUG") {
    return spdlog::level::debug;
  }
  if (normalized == "INFO") {
    return spdlog::level::info;
  }
  if (normalized == "WARN" || normalized == "WARNING") {
    return spdlog::level::warn;
  }
  if (normalized == "ERROR" || normalized == "ERR") {
    return spdlog::level::err;
  }
  if (normalized == "CRITICAL") {
    return spdlog::level::critical;
  }
  if (normalized == "OFF") {
    return spdlog::level::off;
  }

  return std::unexpected("Unsupported logger level: " + std::string(level));
}

}  // namespace utils::logging::detail

// 构造函数实现
Logger::Logger(std::source_location loc) : loc_(std::move(loc)) {}

// 简单字符串日志函数实现
auto Logger::trace(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::trace, msg);
}

auto Logger::debug(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::debug, msg);
}

auto Logger::info(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::info, msg);
}

auto Logger::warn(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::warn, msg);
}

auto Logger::error(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::err, msg);
}

auto Logger::critical(std::string_view msg) const -> void {
  spdlog::default_logger()->log(
      spdlog::source_loc{loc_.file_name(), static_cast<int>(loc_.line()), loc_.function_name()},
      spdlog::level::critical, msg);
}

// 日志管理函数实现
namespace utils::logging {

auto initialize(const std::optional<std::string>& configured_level)
    -> std::expected<void, std::string> {
  try {
    auto logs_dir_result = utils::path::GetAppDataSubdirectory("logs");
    if (!logs_dir_result) {
      return std::unexpected("Failed to get log directory: " + logs_dir_result.error());
    }

    auto log_file_path = logs_dir_result.value() / "app.log";

    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::msvc_sink_mt>());
    sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(log_file_path.string(),
                                                                           5 * 1024 * 1024, 3));

    // 使用独立后台日志线程解耦磁盘 I/O，队列满时丢弃最旧条目，避免阻塞音视频等实时线程；
    // 仍保留 flush_on(trace) 在后台线程内及时落盘，保证排障、打开日志目录与场景测试可立即读到。
    spdlog::init_thread_pool(8192, 1);
    auto logger = std::make_shared<spdlog::async_logger>(
        "spinning_momo", sinks.begin(), sinks.end(), spdlog::thread_pool(),
        spdlog::async_overflow_policy::overrun_oldest);

    logger->set_pattern(core::build_config::is_debug_build()
                            ? "%Y-%m-%d %H:%M:%S.%e [%^%l%$] [%g:%#] %v"
                            : "%Y-%m-%d %H:%M:%S.%e [%^%l%$] [%s:%#] %v");

    auto resolved_level = detail::default_level();
    std::optional<std::string> level_warning;
    if (configured_level.has_value() && !configured_level->empty()) {
      auto parse_result = detail::parse_level(configured_level.value());
      if (parse_result) {
        resolved_level = parse_result.value();
      } else {
        level_warning = parse_result.error() + ", fallback to default level";
      }
    }

    logger->set_level(resolved_level);
    logger->flush_on(spdlog::level::trace);
    spdlog::register_logger(logger);
    spdlog::set_default_logger(logger);

    if (level_warning.has_value()) {
      logger->warn("{}", level_warning.value());
    }

    return {};
  } catch (const spdlog::spdlog_ex& ex) {
    return std::unexpected(std::string("Log initialization failed: ") + ex.what());
  }
}

auto shutdown() -> void {
  auto logger = spdlog::default_logger();
  if (logger) {
    logger->flush();
  }
  spdlog::shutdown();
}

auto flush() -> void {
  auto logger = spdlog::default_logger();
  if (logger) {
    logger->flush();
  }
}

auto set_level(std::string_view level) -> std::expected<void, std::string> {
  auto logger = spdlog::default_logger();
  if (!logger) {
    return std::unexpected("Logger is not initialized");
  }

  auto parse_result = detail::parse_level(level);
  if (!parse_result) {
    return std::unexpected(parse_result.error());
  }

  logger->set_level(parse_result.value());
  logger->flush();
  return {};
}

}  // namespace utils::logging
