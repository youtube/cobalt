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

/-!
# Starboard Application Lifecycle Types (Trusted)

Core state, event, and transition-plan types shared between the human-audited
specification (`trusted/Spec.lean`), the implementation (`Machine.lean`), and
the proofs (`Proofs.lean`).
-/

namespace Starboard.AppLifecycle

/-- Mirrors `starboard::Application::State` in
    `starboard/shared/starboard/application.h`. -/
inductive AppState where
  | unstarted
  | started
  | blurred
  | concealed
  | frozen
  | stopped
  deriving DecidableEq, Repr

/-- The 9 lifecycle `SbEventType` values (from `starboard/event.h`) that
    drive state transitions in `Application::DispatchAndDelete()`. -/
inductive LifecycleEvent where
  | preload
  | start
  | blur
  | focus
  | conceal
  | reveal
  | freeze
  | unfreeze
  | stop
  deriving DecidableEq, Repr

/-- Action plan executed by `Application::DispatchAndDelete()` for one
    `(AppState, LifecycleEvent)` pair:
    - `synthesized`: synthesized events dispatched first (or instead of the
      original event, as for post-launch `Start`) via
      `HandleEventAndUpdateState(new Event(ev, timestamp, NULL, NULL))`.
    - `deliverOriginal`: if `true`, then pass the incoming `scoped_event` to
      `HandleEventAndUpdateState(scoped_event.release())`, preserving its
      `data` (e.g. `SbEventStartData`), `destructor`/`EventHandledCallback`,
      `wake_or_stop_epoch`, and `error_level`.
    - `stopUnstarted`: if `true`, transition directly from `kStateUnstarted` to
      `kStateStopped`, record `error_level`, and return `false` without
      delivering any event to `SbEventHandle`. -/
structure TransitionPlan where
  synthesized : List LifecycleEvent := []
  deliverOriginal : Bool := false
  stopUnstarted : Bool := false
  deriving DecidableEq, Repr

end Starboard.AppLifecycle
