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

#include "cobalt/common/ui_plane_visibility_android.h"

#include <atomic>

namespace cobalt {

namespace {
std::atomic<bool> g_ui_plane_hidden_requested{false};
}  // namespace

void SetUiPlaneHiddenRequested(bool hidden) {
  g_ui_plane_hidden_requested.store(hidden, std::memory_order_release);
}

bool IsUiPlaneHiddenRequested() {
  return g_ui_plane_hidden_requested.load(std::memory_order_acquire);
}

}  // namespace cobalt
