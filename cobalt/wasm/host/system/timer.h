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

#ifndef COBALT_WASM_HOST_SYSTEM_TIMER_H_
#define COBALT_WASM_HOST_SYSTEM_TIMER_H_

#include "base/time/time.h"
#include "base/timer/timer.h"
#include "cobalt/wasm/gen/host/system_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"

namespace cobalt::wasm {

// A timer of system.widl. The env of the instance owns it, as a resource:
// set_timer() gives it to the env, and cancel_timer() removes it. A timer
// that runs once is removed from a task of its own, after it has run.
class Timer final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kSystemTimer;

  // Starts the timer. `callback` runs from a task on the instance's thread
  // when `delay` has passed: once, or with `repeat` again and again, until
  // the timer is cancelled. `env` is the instance of the timer, and is not
  // null. The caller gives the timer to that env at once, with
  // AddResource().
  Timer(const WasmEnvPtr& env,
        base::TimeDelta delay,
        bool repeat,
        CobaltSystemTimerCallback callback);
  ~Timer() override;

 private:
  // WasmResource:
  void OnWasmEnvShutdown() override;

  // Runs OnFired() after `delay_`.
  void Start();

  // The delay has passed. Does nothing if the instance is dead. A timer that
  // repeats starts again, and one that runs once posts the task that
  // removes it from the env. Then the callback runs. `this` can be gone
  // when the callback returns: the guest can cancel the timer in it.
  void OnFired();

  const WasmEnvPtr env_;
  const base::TimeDelta delay_;
  const bool repeat_;
  const CobaltSystemTimerCallback callback_;
  // Also for a timer that repeats: OnFired() starts it again.
  base::OneShotTimer timer_;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_SYSTEM_TIMER_H_
