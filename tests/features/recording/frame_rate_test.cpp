#include "vendor/std.hpp"

#include "vendor/doctest.hpp"

#include "features/recording/frame_rate.hpp"

using features::recording::video::check_frame_rate;
using features::recording::video::FrameRateMonitor;

TEST_CASE("Recording ignores startup drops and resets the streak at exactly five percent") {
  FrameRateMonitor monitor;
  std::uint64_t submitted = 0;
  std::uint64_t target = 0;
  auto second = [&](unsigned skipped) {
    target += 120;
    submitted += 120 - skipped;
    return check_frame_rate(monitor, target, submitted, 120);
  };

  // 4K120 实录开头的跳帧分布：第六秒恰好为 5%，其后恢复。
  for (auto skipped : {33u, 33u, 29u, 28u, 29u, 6u, 0u, 0u, 0u, 0u, 28u, 0u}) {
    CHECK_FALSE(second(skipped));
  }
  CHECK_FALSE(second(7));
  CHECK_FALSE(second(7));
  CHECK(second(7));
}

TEST_CASE("Recording counts only complete seconds and scales the threshold with FPS") {
  FrameRateMonitor monitor;
  CHECK_FALSE(check_frame_rate(monitor, 180, 0, 60));
  CHECK_FALSE(check_frame_rate(monitor, 240, 56, 60));
  CHECK_FALSE(check_frame_rate(monitor, 300, 112, 60));
  CHECK_FALSE(check_frame_rate(monitor, 359, 168, 60));
  CHECK(check_frame_rate(monitor, 360, 168, 60));
}

TEST_CASE("A late wakeup accounts for each missing second on the recording clock") {
  FrameRateMonitor monitor;
  CHECK_FALSE(check_frame_rate(monitor, 90, 0, 30));
  CHECK_FALSE(check_frame_rate(monitor, 119, 29, 30));
  // 第四秒只跳 1 帧，之后两个完整秒没有提交；同一时间格重试不重复计数。
  CHECK_FALSE(check_frame_rate(monitor, 185, 29, 30));
  CHECK_FALSE(check_frame_rate(monitor, 185, 29, 30));
  CHECK(check_frame_rate(monitor, 210, 54, 30));
}
