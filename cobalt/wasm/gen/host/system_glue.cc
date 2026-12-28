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

// Generated from system.widl. The glue of the interface `system`: the code
// between the raw functions (`system_raw.h`) and the functions of host code
// (`system_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/gen/host/system_host.h"
#include "cobalt/wasm/gen/host/system_raw.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

// typedef void TimerCallback();
void RunCobaltSystemTimerCallback(const WasmEnvPtr& env_, uint32_t id_) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_v(*instance_, id_);
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void PageVisibilityCallback(bool visible);
void RunCobaltSystemPageVisibilityCallback(const WasmEnvPtr& env_,
                                           uint32_t id_,
                                           bool visible) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_vi(*instance_, id_, visible ? 1 : 0);
  DCHECK(!env_ || instance_->EndExport());
}

}  // namespace

namespace raw {

// MODULE_IMPORT void monotonic_time(Timestamp* time);
void cobalt_system_monotonic_time(WasmEnv& env, uint32_t time) {
  DCHECK(env.BeginImport());
  CobaltSystemTimestamp* time_ = env.GuestValue<CobaltSystemTimestamp>(time);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_system_monotonic_time(env.GetWeakPtr(), time_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void wall_time(Timestamp* time);
void cobalt_system_wall_time(WasmEnv& env, uint32_t time) {
  DCHECK(env.BeginImport());
  CobaltSystemTimestamp* time_ = env.GuestValue<CobaltSystemTimestamp>(time);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_system_wall_time(env.GetWeakPtr(), time_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
uint32_t cobalt_system_set_timer(WasmEnv& env,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback) {
  DCHECK(env.BeginImport());
  const CobaltRuntimeHandle result_ = cobalt::wasm::cobalt_system_set_timer(
      env.GetWeakPtr(), delay_ms, repeat != 0,
      base::BindRepeating(&RunCobaltSystemTimerCallback, env.GetWeakPtr(),
                          callback));
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void cancel_timer(Handle timer);
void cobalt_system_cancel_timer(WasmEnv& env, uint32_t timer) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_system_cancel_timer(env.GetWeakPtr(), timer);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT Handle watch_page_visibility(PageVisibilityCallback callback);
uint32_t cobalt_system_watch_page_visibility(WasmEnv& env, uint32_t callback) {
  DCHECK(env.BeginImport());
  const CobaltRuntimeHandle result_ =
      cobalt::wasm::cobalt_system_watch_page_visibility(
          env.GetWeakPtr(),
          base::BindRepeating(&RunCobaltSystemPageVisibilityCallback,
                              env.GetWeakPtr(), callback));
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void unwatch_page_visibility(Handle watch);
void cobalt_system_unwatch_page_visibility(WasmEnv& env, uint32_t watch) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_system_unwatch_page_visibility(env.GetWeakPtr(), watch);
  DCHECK(env.EndImport());
}

}  // namespace raw

}  // namespace cobalt::wasm
