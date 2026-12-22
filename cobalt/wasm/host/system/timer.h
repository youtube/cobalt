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

// Guest timer resource owned by WasmEnv. One-shot timers post their own
// removal after firing; repeating timers run until cancelled or env shutdown.
class Timer final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kSystemTimer;

  // Starts the timer on `env->task_runner()`. Register immediately with
  // `env->AddResource()`.
  Timer(const WasmEnvPtr& env,
        base::TimeDelta delay,
        bool repeat,
        CobaltSystemTimerCallback callback);
  ~Timer() override;

 private:
  // WasmResource:
  void OnWasmEnvShutdown() override;

  void Start();

  // Fires on the instance thread. May be destroyed during `callback_.Run()` if
  // the guest cancels the timer.
  void OnFired();

  const WasmEnvPtr env_;
  const base::TimeDelta delay_;
  const bool repeat_;
  const CobaltSystemTimerCallback callback_;
  // Also used for repeating timers by restarting in OnFired().
  base::OneShotTimer timer_;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_SYSTEM_TIMER_H_
