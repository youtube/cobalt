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

#include "cc/paint/cobalt_image_decode_cancel.h"

namespace cc {

namespace {

thread_local const std::atomic<bool>* g_current_image_decode_cancel_flag =
    nullptr;

}  // namespace

ScopedImageDecodeCancelFlag::ScopedImageDecodeCancelFlag(
    const std::atomic<bool>* cancel_flag)
    : previous_flag_(g_current_image_decode_cancel_flag) {
  g_current_image_decode_cancel_flag = cancel_flag;
}

ScopedImageDecodeCancelFlag::~ScopedImageDecodeCancelFlag() {
  g_current_image_decode_cancel_flag = previous_flag_;
}

bool IsCurrentImageDecodeCanceled() {
  const std::atomic<bool>* flag = g_current_image_decode_cancel_flag;
  return flag && flag->load(std::memory_order_acquire);
}

}  // namespace cc
