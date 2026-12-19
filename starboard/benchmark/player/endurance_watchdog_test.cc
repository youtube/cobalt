// Copyright 2026 The Cobalt Authors. All Rights Reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "starboard/benchmark/player/endurance_watchdog.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

// Long enough that a step that ends at once never reaches it.
constexpr auto kNeverReached = std::chrono::hours(1);
// Short, so that the tests of a hung step are quick.
constexpr auto kShortTimeout = std::chrono::milliseconds(10);
// How long a test waits for a report that has to come.
constexpr auto kWaitForReport = std::chrono::seconds(30);

// Lets a test wait until the watchdog has reported.
class Reports {
 public:
  void Add() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++count_;
    condition_variable_.notify_all();
  }

  // Returns false if no report came.
  bool WaitForOne() {
    std::unique_lock<std::mutex> lock(mutex_);
    return condition_variable_.wait_for(lock, kWaitForReport,
                                        [this] { return count_ > 0; });
  }

  int count() {
    std::lock_guard<std::mutex> lock(mutex_);
    return count_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable condition_variable_;
  int count_ = 0;
};

TEST(EnduranceWatchdogTest, DoesNotReportStepThatEndsInTime) {
  Reports reports;
  EnduranceWatchdog watchdog(kNeverReached);

  watchdog.Begin([&reports] { reports.Add(); });

  EXPECT_FALSE(watchdog.End());
  EXPECT_EQ(reports.count(), 0);
}

TEST(EnduranceWatchdogTest, ReportsHungStepWhileItRuns) {
  Reports reports;
  EnduranceWatchdog watchdog(kShortTimeout);

  watchdog.Begin([&reports] { reports.Add(); });
  // The report comes before End(), that is, while the step is still running.
  ASSERT_TRUE(reports.WaitForOne());

  EXPECT_TRUE(watchdog.End());
  EXPECT_EQ(reports.count(), 1);
}

TEST(EnduranceWatchdogTest, ReportsHungStepOnlyOnce) {
  Reports reports;
  EnduranceWatchdog watchdog(kShortTimeout);

  watchdog.Begin([&reports] { reports.Add(); });
  ASSERT_TRUE(reports.WaitForOne());
  // Several timeouts pass without another report.
  std::this_thread::sleep_for(5 * kShortTimeout);

  EXPECT_TRUE(watchdog.End());
  EXPECT_EQ(reports.count(), 1);
}

TEST(EnduranceWatchdogTest, EachStepIsWatchedOnItsOwn) {
  Reports first_reports;
  Reports second_reports;
  EnduranceWatchdog watchdog(kShortTimeout);

  watchdog.Begin([&first_reports] { first_reports.Add(); });
  ASSERT_TRUE(first_reports.WaitForOne());
  EXPECT_TRUE(watchdog.End());

  watchdog.Begin([&second_reports] { second_reports.Add(); });
  ASSERT_TRUE(second_reports.WaitForOne());
  EXPECT_TRUE(watchdog.End());

  EXPECT_EQ(first_reports.count(), 1);
  EXPECT_EQ(second_reports.count(), 1);
}

TEST(EnduranceWatchdogTest, DoesNotReportAfterEnd) {
  Reports reports;
  {
    EnduranceWatchdog watchdog(kShortTimeout);
    watchdog.Begin([&reports] { reports.Add(); });
    const bool hung = watchdog.End();
    const int reports_at_end = reports.count();
    EXPECT_EQ(reports_at_end, hung ? 1 : 0);

    std::this_thread::sleep_for(5 * kShortTimeout);
    EXPECT_EQ(reports.count(), reports_at_end);
  }
  EXPECT_LE(reports.count(), 1);
}

TEST(EnduranceWatchdogTest, EndWaitsForRunningReport) {
  Reports reports;
  std::mutex mutex;
  std::condition_variable condition_variable;
  bool report_may_finish = false;
  EnduranceWatchdog watchdog(kShortTimeout);

  watchdog.Begin([&] {
    reports.Add();
    std::unique_lock<std::mutex> lock(mutex);
    condition_variable.wait(lock, [&] { return report_may_finish; });
  });
  ASSERT_TRUE(reports.WaitForOne());

  // The report is now running. End() must not return before it has.
  std::atomic<bool> ended{false};
  std::thread ending_thread([&] {
    EXPECT_TRUE(watchdog.End());
    ended = true;
  });
  std::this_thread::sleep_for(5 * kShortTimeout);
  EXPECT_FALSE(ended);

  {
    std::lock_guard<std::mutex> lock(mutex);
    report_may_finish = true;
  }
  condition_variable.notify_all();
  ending_thread.join();
  EXPECT_TRUE(ended);
}

TEST(EnduranceWatchdogTest, DestructorWaitsForRunningReport) {
  Reports reports;
  std::mutex mutex;
  std::condition_variable condition_variable;
  bool report_may_finish = false;
  auto watchdog = std::make_unique<EnduranceWatchdog>(kShortTimeout);

  watchdog->Begin([&] {
    reports.Add();
    std::unique_lock<std::mutex> lock(mutex);
    condition_variable.wait(lock, [&] { return report_may_finish; });
  });
  ASSERT_TRUE(reports.WaitForOne());

  // The report is now running. The destructor must not return before it has.
  std::atomic<bool> destroyed{false};
  std::thread destroying_thread([&] {
    watchdog.reset();
    destroyed = true;
  });
  std::this_thread::sleep_for(5 * kShortTimeout);
  EXPECT_FALSE(destroyed);

  {
    std::lock_guard<std::mutex> lock(mutex);
    report_may_finish = true;
  }
  condition_variable.notify_all();
  destroying_thread.join();
  EXPECT_TRUE(destroyed);
}

TEST(EnduranceWatchdogTest, CanBeDestroyedDuringStep) {
  Reports reports;
  {
    EnduranceWatchdog watchdog(kNeverReached);
    watchdog.Begin([&reports] { reports.Add(); });
  }
  EXPECT_EQ(reports.count(), 0);
}

}  // namespace
}  // namespace starboard
