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

// Host implementations of the `system` interface.

#include "cobalt/wasm/gen/host/system_host.h"

#include <stdint.h>

#include <memory>
#include <utility>

#include "base/time/time.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/system/page_visibility_watch.h"
#include "cobalt/wasm/host/system/timer.h"

namespace cobalt::wasm {

void cobalt_system_monotonic_time(const WasmEnvPtr& env,
                                  CobaltSystemTimestamp* time) {
  *time = base::TimeTicks::Now().since_origin().InMicroseconds();
}

void cobalt_system_wall_time(const WasmEnvPtr& env,
                             CobaltSystemTimestamp* time) {
  *time = (base::Time::Now() - base::Time::UnixEpoch()).InMicroseconds();
}

CobaltRuntimeHandle cobalt_system_set_timer(
    const WasmEnvPtr& env,
    uint32_t delay_ms,
    bool repeat,
    CobaltSystemTimerCallback callback) {
  return env->AddResource(std::make_unique<Timer>(
      env, base::Milliseconds(delay_ms), repeat, std::move(callback)));
}

void cobalt_system_cancel_timer(const WasmEnvPtr& env,
                                CobaltRuntimeHandle timer) {
  env->RemoveResource(timer, Timer::kType);
}

CobaltRuntimeHandle cobalt_system_watch_page_visibility(
    const WasmEnvPtr& env,
    CobaltSystemPageVisibilityCallback callback) {
  return env->AddResource(
      std::make_unique<PageVisibilityWatch>(env, std::move(callback)));
}

void cobalt_system_unwatch_page_visibility(const WasmEnvPtr& env,
                                           CobaltRuntimeHandle watch) {
  env->RemoveResource(watch, PageVisibilityWatch::kType);
}

}  // namespace cobalt::wasm
