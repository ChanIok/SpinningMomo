#pragma once

#include "vendor/std.hpp"

namespace features::recording::video {

struct FrameRateMonitor {
  std::uint64_t completed_seconds = 0;
  std::uint64_t last_submitted = 0;
  unsigned consecutive_low_seconds = 0;
};

// 每次提交前按录制时钟结算完整秒。跨秒唤醒时，新增提交只属于首个窗口，
// 中间错过的整秒没有提交；当前时间格归入尚未结束的窗口。
inline auto check_frame_rate(FrameRateMonitor& monitor, std::uint64_t target,
                             std::uint64_t submitted, std::uint32_t fps) -> bool {
  constexpr unsigned warmup_seconds = 3;
  constexpr unsigned warning_seconds = 3;
  constexpr unsigned skipped_percent = 5;

  while (target >= (monitor.completed_seconds + 1) * fps) {
    ++monitor.completed_seconds;
    const auto accepted = submitted - monitor.last_submitted;
    monitor.last_submitted = submitted;
    if (monitor.completed_seconds <= warmup_seconds) {
      continue;
    }

    const auto skipped = fps - accepted;
    if (skipped * 100 > std::uint64_t{fps} * skipped_percent) {
      if (++monitor.consecutive_low_seconds == warning_seconds) {
        return true;
      }
    } else {
      monitor.consecutive_low_seconds = 0;
    }
  }
  return false;
}

}  // namespace features::recording::video
