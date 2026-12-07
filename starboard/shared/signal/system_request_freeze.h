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

#ifndef STARBOARD_SHARED_SIGNAL_SYSTEM_REQUEST_FREEZE_H_
#define STARBOARD_SHARED_SIGNAL_SYSTEM_REQUEST_FREEZE_H_

#include "starboard/shared/internal_only.h"

namespace starboard {

// Callback invoked by FreezeDone() to stop the process (defaults to raising
// SIGSTOP). Exposed for unit tests so FreezeDone() can be verified in-process
// without stopping the test runner itself.
using FreezeDoneStopHandler = void (*)();

// Replaces the stop handler invoked by FreezeDone() and returns the previous
// handler. Passing nullptr restores the default raise(SIGSTOP) action.
FreezeDoneStopHandler SetFreezeDoneStopHandlerForTesting(
    FreezeDoneStopHandler handler);

}  // namespace starboard

#endif  // STARBOARD_SHARED_SIGNAL_SYSTEM_REQUEST_FREEZE_H_
