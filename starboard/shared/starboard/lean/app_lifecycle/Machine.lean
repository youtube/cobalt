/-
Copyright 2026 The Cobalt Authors. All Rights Reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-/

import trusted.Types

/-!
# Starboard Application Lifecycle Machine

Executable implementation of the 6-state x 9-event transition planner and
atomic single-step state update matching `Application::DispatchAndDelete()` and
`Application::HandleEventAndUpdateState()` in
`starboard/shared/starboard/application.cc`.
-/

namespace Starboard.AppLifecycle

/-- Pure transition planner for `Application::DispatchAndDelete()`. -/
def plan : AppState → LifecycleEvent → TransitionPlan
  -- From kStateUnstarted
  | .unstarted, .preload  => { deliverOriginal := true }
  | .unstarted, .start    => { deliverOriginal := true }
  | .unstarted, .stop     => { stopUnstarted := true }
  | .unstarted, _         => {}

  -- From kStateStarted
  | .started,   .blur     => { deliverOriginal := true }
  | .started,   .conceal  =>
      { synthesized := [.blur], deliverOriginal := true }
  | .started,   .freeze   =>
      { synthesized := [.blur, .conceal], deliverOriginal := true }
  | .started,   .stop     =>
      { synthesized := [.blur, .conceal, .freeze], deliverOriginal := true }
  | .started,   _         => {}

  -- From kStateBlurred
  | .blurred,   .start    => { synthesized := [.focus] }
  | .blurred,   .focus    => { deliverOriginal := true }
  | .blurred,   .conceal  => { deliverOriginal := true }
  | .blurred,   .freeze   =>
      { synthesized := [.conceal], deliverOriginal := true }
  | .blurred,   .stop     =>
      { synthesized := [.conceal, .freeze], deliverOriginal := true }
  | .blurred,   _         => {}

  -- From kStateConcealed
  | .concealed, .start    => { synthesized := [.reveal, .focus] }
  | .concealed, .focus    =>
      { synthesized := [.reveal], deliverOriginal := true }
  | .concealed, .reveal   => { deliverOriginal := true }
  | .concealed, .freeze   => { deliverOriginal := true }
  | .concealed, .stop     =>
      { synthesized := [.freeze], deliverOriginal := true }
  | .concealed, _         => {}

  -- From kStateFrozen
  | .frozen,    .start    => { synthesized := [.unfreeze, .reveal, .focus] }
  | .frozen,    .focus    =>
      { synthesized := [.unfreeze, .reveal], deliverOriginal := true }
  | .frozen,    .reveal   =>
      { synthesized := [.unfreeze], deliverOriginal := true }
  | .frozen,    .unfreeze => { deliverOriginal := true }
  | .frozen,    .stop     => { deliverOriginal := true }
  | .frozen,    _         => {}

  -- From kStateStopped (absorbing)
  | .stopped,   _         => {}

/-- Atomic single-step state update matching
    `Application::HandleEventAndUpdateState()`. -/
def atomicNextState : AppState → LifecycleEvent → Option AppState
  | .unstarted, .preload  => some .concealed
  | .unstarted, .start    => some .started
  | .started,   .blur     => some .blurred
  | .blurred,   .focus    => some .started
  | .blurred,   .conceal  => some .concealed
  | .concealed, .reveal   => some .blurred
  | .concealed, .freeze   => some .frozen
  | .frozen,    .unfreeze => some .concealed
  | .frozen,    .stop     => some .stopped
  | _,          _         => none

end Starboard.AppLifecycle
