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

// Header-only C++17 lookup interface for Starboard's Lean-verified application
// lifecycle state machine.

#ifndef STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_LOOKUP_H_
#define STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_LOOKUP_H_

#include <cstddef>
#include <optional>

#include "starboard/shared/starboard/app_lifecycle_types.h"
#include "starboard/shared/starboard/generated/app_lifecycle_tables.h"

namespace starboard::app_lifecycle {

// Returns the verified transition plan for handling |event| in |state|.
// Returns a zero-initialized no-op plan if |state| or |event| is out of range.
constexpr TransitionPlan LookupPlan(State state, Event event) {
  const auto state_index = static_cast<size_t>(state);
  const auto event_index = static_cast<size_t>(event);
  if (state_index >= kStateCount || event_index >= kEventCount) {
    return TransitionPlan{};
  }
  return kPlans[state_index][event_index];
}

// Returns the next state after delivering a single legal |event| in |state|,
// or std::nullopt if the transition is illegal or out of range.
constexpr std::optional<State> LookupNextState(State state, Event event) {
  const auto state_index = static_cast<size_t>(state);
  const auto event_index = static_cast<size_t>(event);
  if (state_index >= kStateCount || event_index >= kEventCount) {
    return std::nullopt;
  }
  return kNextState[state_index][event_index];
}

}  // namespace starboard::app_lifecycle

#endif  // STARBOARD_SHARED_STARBOARD_APP_LIFECYCLE_LOOKUP_H_
