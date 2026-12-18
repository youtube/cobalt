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

#ifndef STARBOARD_BENCHMARK_PLAYER_ENDURANCE_WATCHDOG_H_
#define STARBOARD_BENCHMARK_PLAYER_ENDURANCE_WATCHDOG_H_

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace starboard {

// Reports a step that takes longer than a timeout while it is still running.
// The blocking SbPlayer calls cannot be interrupted, so a stuck call would
// otherwise leave no trace of where the test stopped.
//
// Begin() and End() bracket one step and must be called in turn from one
// thread. The callback given to Begin() runs on the watchdog's own thread, at
// most once, and only between that Begin() and its End(): End() and the
// destructor wait for a callback that is running. The callback must not call
// the watchdog.
class EnduranceWatchdog {
 public:
  using Clock = std::chrono::steady_clock;

  explicit EnduranceWatchdog(Clock::duration timeout);
  ~EnduranceWatchdog();

  EnduranceWatchdog(const EnduranceWatchdog&) = delete;
  EnduranceWatchdog& operator=(const EnduranceWatchdog&) = delete;

  // Starts a step. |on_hang| is called if End() does not follow within the
  // timeout.
  void Begin(std::function<void()> on_hang);

  // Ends the step. Returns true if it was reported as hung.
  bool End();

 private:
  void Run();

  const Clock::duration timeout_;

  std::mutex mutex_;
  std::condition_variable condition_variable_;
  bool stopped_ = false;
  // True between Begin() and End().
  bool armed_ = false;
  // True once |on_hang_| was called for the current step.
  bool fired_ = false;
  std::function<void()> on_hang_;
  Clock::time_point deadline_;

  // Declared last so that the members above are initialized when it starts.
  std::thread thread_;
};

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_PLAYER_ENDURANCE_WATCHDOG_H_
