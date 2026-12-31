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

// DO NOT EDIT: Generated from
// starboard/shared/starboard/lean/app_lifecycle/ by
// starboard/shared/starboard/lean/verify.sh --update.

#ifndef STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_
#define STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_

#include <optional>

#include "starboard/shared/starboard/app_lifecycle_types.h"

namespace starboard::app_lifecycle {

// clang-format off
inline constexpr TransitionPlan kPlans[kStateCount][kEventCount] = {
    /* kUnstarted */ {
        /* kPreload */ {0, {}, true, false},
        /* kStart */ {0, {}, true, false},
        /* kBlur */ {0, {}, false, false},
        /* kFocus */ {0, {}, false, false},
        /* kConceal */ {0, {}, false, false},
        /* kReveal */ {0, {}, false, false},
        /* kFreeze */ {0, {}, false, false},
        /* kUnfreeze */ {0, {}, false, false},
        /* kStop */ {0, {}, false, true},
    },
    /* kStarted */ {
        /* kPreload */ {0, {}, false, false},
        /* kStart */ {0, {}, false, false},
        /* kBlur */ {0, {}, true, false},
        /* kFocus */ {0, {}, false, false},
        /* kConceal */ {1, {kBlur}, true, false},
        /* kReveal */ {0, {}, false, false},
        /* kFreeze */ {2, {kBlur, kConceal}, true, false},
        /* kUnfreeze */ {0, {}, false, false},
        /* kStop */ {3, {kBlur, kConceal, kFreeze}, true, false},
    },
    /* kBlurred */ {
        /* kPreload */ {0, {}, false, false},
        /* kStart */ {1, {kFocus}, false, false},
        /* kBlur */ {0, {}, false, false},
        /* kFocus */ {0, {}, true, false},
        /* kConceal */ {0, {}, true, false},
        /* kReveal */ {0, {}, false, false},
        /* kFreeze */ {1, {kConceal}, true, false},
        /* kUnfreeze */ {0, {}, false, false},
        /* kStop */ {2, {kConceal, kFreeze}, true, false},
    },
    /* kConcealed */ {
        /* kPreload */ {0, {}, false, false},
        /* kStart */ {2, {kReveal, kFocus}, false, false},
        /* kBlur */ {0, {}, false, false},
        /* kFocus */ {1, {kReveal}, true, false},
        /* kConceal */ {0, {}, false, false},
        /* kReveal */ {0, {}, true, false},
        /* kFreeze */ {0, {}, true, false},
        /* kUnfreeze */ {0, {}, false, false},
        /* kStop */ {1, {kFreeze}, true, false},
    },
    /* kFrozen */ {
        /* kPreload */ {0, {}, false, false},
        /* kStart */ {3, {kUnfreeze, kReveal, kFocus}, false, false},
        /* kBlur */ {0, {}, false, false},
        /* kFocus */ {2, {kUnfreeze, kReveal}, true, false},
        /* kConceal */ {0, {}, false, false},
        /* kReveal */ {1, {kUnfreeze}, true, false},
        /* kFreeze */ {0, {}, false, false},
        /* kUnfreeze */ {0, {}, true, false},
        /* kStop */ {0, {}, true, false},
    },
    /* kStopped */ {
        /* kPreload */ {0, {}, false, false},
        /* kStart */ {0, {}, false, false},
        /* kBlur */ {0, {}, false, false},
        /* kFocus */ {0, {}, false, false},
        /* kConceal */ {0, {}, false, false},
        /* kReveal */ {0, {}, false, false},
        /* kFreeze */ {0, {}, false, false},
        /* kUnfreeze */ {0, {}, false, false},
        /* kStop */ {0, {}, false, false},
    },
};

// Indexed by [state][event]; {} (std::nullopt) means illegal in
// starboard/event.h.
inline constexpr std::optional<State> kNextState[kStateCount][kEventCount] = {
    /* kUnstarted */ {kConcealed, kStarted, {}, {}, {}, {}, {}, {}, {}},
    /* kStarted */ {{}, {}, kBlurred, {}, {}, {}, {}, {}, {}},
    /* kBlurred */ {{}, {}, {}, kStarted, kConcealed, {}, {}, {}, {}},
    /* kConcealed */ {{}, {}, {}, {}, {}, kBlurred, kFrozen, {}, {}},
    /* kFrozen */ {{}, {}, {}, {}, {}, {}, {}, kConcealed, kStopped},
    /* kStopped */ {{}, {}, {}, {}, {}, {}, {}, {}, {}},
};
// clang-format on

}  // namespace starboard::app_lifecycle

#endif  // STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_
