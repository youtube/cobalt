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
  timer_.SetTaskRunner(env->task_runner());
  Start();
}

Timer::~Timer() = default;

void Timer::OnWasmEnvShutdown() {
  timer_.Stop();
}

void Timer::Start() {
  timer_.Start(FROM_HERE, delay_, this, &Timer::OnFired);
}

void Timer::OnFired() {
  if (!env_) {
    return;
  }
  if (repeat_) {
    // Reschedule before running the callback so the interval is measured from
    // callback start (the callback may cancel and destroy `this`).
    Start();
  } else {
    // Defer removal by handle so cancelling inside the callback or env shutdown
    // safely turns this task into a no-op.
    env_->task_runner()->PostTask(
        FROM_HERE,
        base::BindOnce(&WasmEnv::RemoveResource, env_, handle(), kType));
  }
  // `this` may be destroyed during Run(); do not access members afterwards.
  callback_.Run();
}

}  // namespace cobalt::wasm
