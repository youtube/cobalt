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

#include "cobalt/wasm/host/system/page_visibility_watch.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"

namespace cobalt::wasm {

PageVisibilityWatch::PageVisibilityWatch(
    const WasmEnvPtr& env,
    CobaltSystemPageVisibilityCallback callback)
    : WasmResource(kType), env_(env), callback_(std::move(callback)) {
  // Unretained is safe: `this` owns the subscription.
  subscription_ = env->AddPageVisibilityCallback(base::BindRepeating(
      &PageVisibilityWatch::PostTellGuest, base::Unretained(this)));
  // The guest takes the page to be visible until it hears otherwise.
  if (!env->is_page_visible()) {
    PostTellGuest(false);
  }
}

PageVisibilityWatch::~PageVisibilityWatch() = default;

void PageVisibilityWatch::PostTellGuest(bool visible) {
  if (!env_) {
    return;
  }
  env_->task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&PageVisibilityWatch::TellGuest,
                                weak_factory_.GetWeakPtr(), visible));
}

void PageVisibilityWatch::TellGuest(bool visible) {
  if (!env_) {
    return;
  }
  // `this` may be destroyed during Run(); do not access members afterwards.
  callback_.Run(visible);
}

}  // namespace cobalt::wasm
