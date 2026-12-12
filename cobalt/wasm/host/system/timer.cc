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

#include "cobalt/wasm/host/system/timer.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"

namespace cobalt::wasm {

Timer::Timer(const WasmEnvPtr& env,
             base::TimeDelta delay,
             bool repeat,
             CobaltSystemTimerCallback callback)
    : WasmResource(kType),
      env_(env),
      delay_(delay),
      repeat_(repeat),
      callback_(std::move(callback)) {
  // The task of the timer runs on the task runner of the instance.
  timer_.SetTaskRunner(env->task_runner());
  Start();
}

// Destroying `timer_` stops it: OnFired() does not run again. The timer can
// be running here: cancel_timer() removes a timer without stopping it.
Timer::~Timer() = default;

void Timer::OnWasmEnvShutdown() {
  timer_.Stop();
}

void Timer::Start() {
  timer_.Start(FROM_HERE, delay_, this, &Timer::OnFired);
}

void Timer::OnFired() {
  if (!env_) {
    // The instance is dead, and the env has not shut down yet: no callback
    // runs any more. The timer does not start again, and stays until the
    // env destroys it.
    return;
  }
  if (repeat_) {
    // Before the callback runs: the delay is from the start of one run to
    // the start of the next. The callback can cancel this timer, which
    // destroys it.
    Start();
  } else {
    // The timer has run for the only time. A task removes it from the env,
    // after the callback has returned. The task has the env and the handle,
    // and not `this`:
    //   - if the guest cancels the timer first, the handle names nothing,
    //     and RemoveResource() does nothing;
    //   - if the instance dies first, `env_` is null and the task does
    //     nothing. The env destroys the timer when it shuts down.
    env_->task_runner()->PostTask(
        FROM_HERE,
        base::BindOnce(&WasmEnv::RemoveResource, env_, handle(), kType));
  }
  // Runs the guest's callback. It does nothing if the guest has dropped the
  // callback. The guest can cancel the timer in it, which destroys `this`,
  // and with it the callback that is running: Run() keeps what it needs of
  // the callback by itself. Nothing of `this` is used after it.
  callback_.Run();
}

}  // namespace cobalt::wasm
