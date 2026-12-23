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

#include <utility>

#include "starboard/common/log.h"

namespace starboard {

EnduranceWatchdog::EnduranceWatchdog(Clock::duration timeout)
    : timeout_(timeout), thread_([this] { Run(); }) {}

EnduranceWatchdog::~EnduranceWatchdog() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true;
  }
  condition_variable_.notify_all();
  thread_.join();
}

void EnduranceWatchdog::Begin(std::function<void()> on_hang) {
  SB_CHECK(on_hang);
  std::lock_guard<std::mutex> lock(mutex_);
  SB_CHECK(!armed_);
  on_hang_ = std::move(on_hang);
  deadline_ = Clock::now() + timeout_;
  armed_ = true;
  fired_ = false;
  condition_variable_.notify_all();
}

bool EnduranceWatchdog::End() {
  // Waits here for a callback that is running, which holds the lock.
  std::lock_guard<std::mutex> lock(mutex_);
  SB_CHECK(armed_);
  armed_ = false;
  on_hang_ = nullptr;
  return fired_;
}

void EnduranceWatchdog::Run() {
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stopped_) {
    if (!armed_ || fired_) {
      condition_variable_.wait(lock);
    } else if (Clock::now() < deadline_) {
      condition_variable_.wait_until(lock, deadline_);
    } else {
      fired_ = true;
      // Called with the lock held, so that End() and the destructor cannot
      // return while it runs.
      on_hang_();
    }
  }
}

}  // namespace starboard
