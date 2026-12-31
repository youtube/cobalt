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

// Shared C++17 types for Starboard's Lean-verified application lifecycle state
// machine, mirroring starboard/shared/starboard/lean/app_lifecycle/trusted/
// Types.lean.

#ifndef STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_TYPES_H_
#define STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_TYPES_H_

#include <cstdint>

namespace starboard::app_lifecycle {

constexpr int kStateCount = 6;
constexpr int kEventCount = 9;
// Guaranteed by synthesized_events_bounded in trusted/Spec.lean.
constexpr int kMaxSynthesized = 3;

enum State : uint8_t {
  kUnstarted = 0,
  kStarted = 1,
  kBlurred = 2,
  kConcealed = 3,
  kFrozen = 4,
  kStopped = 5,
};

enum Event : uint8_t {
  kPreload = 0,
  kStart = 1,
  kBlur = 2,
  kFocus = 3,
  kConceal = 4,
  kReveal = 5,
  kFreeze = 6,
  kUnfreeze = 7,
  kStop = 8,
};

// Action plan executed by Application::DispatchAndDelete() for a single
// (State, Event) pair. Mirrors Starboard.AppLifecycle.TransitionPlan in
// starboard/shared/starboard/lean/app_lifecycle/trusted/Types.lean.
//
// Intentionally omits default member initializers so
// -Wmissing-field-initializers catches schema drift between this struct and
// EmitCpp.lean's generated table.
struct TransitionPlan {
  // Number of active entries in `synthesized` (0..kMaxSynthesized).
  uint8_t synthesized_count;

  // Lifecycle events to synthesize and dispatch before (or instead of) the
  // original event. Entries at index >= synthesized_count are value-initialized
  // padding and unused (not kPreload).
  Event synthesized[kMaxSynthesized];

  // If true, dispatch the original incoming event after `synthesized`,
  // preserving its payload, callback, wake_or_stop_epoch, and error_level.
  bool deliver_original;

  // If true, transition directly from kUnstarted to kStopped, record
  // error_level, and exit the event loop without calling SbEventHandle.
  bool stop_unstarted;
};

}  // namespace starboard::app_lifecycle

#endif  // STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_TYPES_H_
