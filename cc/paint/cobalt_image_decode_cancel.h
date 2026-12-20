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

#ifndef CC_PAINT_COBALT_IMAGE_DECODE_CANCEL_H_
#define CC_PAINT_COBALT_IMAGE_DECODE_CANCEL_H_

#include <atomic>

#include "base/memory/stack_allocated.h"
#include "cc/paint/paint_export.h"

namespace cc {

// Stack-scoped RAII guard that installs a thread-local cancellation flag polled
// by cooperative image decoders during in-flight decode work.
class CC_PAINT_EXPORT ScopedImageDecodeCancelFlag {
  STACK_ALLOCATED();

 public:
  explicit ScopedImageDecodeCancelFlag(const std::atomic<bool>* cancel_flag);
  ScopedImageDecodeCancelFlag(const ScopedImageDecodeCancelFlag&) = delete;
  ScopedImageDecodeCancelFlag& operator=(const ScopedImageDecodeCancelFlag&) =
      delete;
  ~ScopedImageDecodeCancelFlag();

 private:
  const std::atomic<bool>* previous_flag_;
};

// Returns true if the current thread has an active cancel flag whose value is
// set.
CC_PAINT_EXPORT bool IsCurrentImageDecodeCanceled();

}  // namespace cc

#endif  // CC_PAINT_COBALT_IMAGE_DECODE_CANCEL_H_
