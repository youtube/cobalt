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
# Starboard Application Lifecycle Specification (Trusted)

Human-audited specification of the Starboard application lifecycle contract in
`starboard/event.h` and the runtime invariants required by
`starboard/shared/starboard/application.cc`.

This file intentionally does NOT import `Machine.lean`. Helpers and laws below
are parameterized over an abstract `planner` function, which `Proofs.lean`
instantiates with `Machine.plan`. Reviewers audit `trusted/` (`Types.lean` and
`Spec.lean`) plus `verify.sh` / CI (which enforces trusted-spec import
isolation, `--trust=0`, and an exact axiom allowlist); `Machine.lean` and
`Proofs.lean` are verified by Lean's kernel against this specification.
-/

namespace Starboard.AppLifecycle

/-- Single-step state transition relation transcribed directly from the ASCII
    diagram and event contracts in `starboard/event.h`.

    Returns `some s'` iff, when Starboard's lifecycle state is `s`, Starboard
    may legally deliver `ev` to `SbEventHandle` and then advance its state to
    `s'`. Returns `none` otherwise. -/
def legalEdge : AppState → LifecycleEvent → Option AppState
  | .unstarted, .start    => some .started
  | .unstarted, .preload  => some .concealed
  | .started,   .blur     => some .blurred
  | .blurred,   .focus    => some .started
  | .blurred,   .conceal  => some .concealed
  | .concealed, .reveal   => some .blurred
  | .concealed, .freeze   => some .frozen
  | .frozen,    .unfreeze => some .concealed
  | .frozen,    .stop     => some .stopped
  | _,          _         => none

/-- Executes a sequence of delivered events step-by-step against `legalEdge`,
    returning the final state and the list of states visited (including the
    starting state), or `none` if any step is not a legal edge. -/
def runEdgesVisited :
    AppState → List LifecycleEvent → Option (AppState × List AppState)
  | s, [] => some (s, [s])
  | s, ev :: rest =>
      match legalEdge s ev with
      | none => none
      | some s' =>
          match runEdgesVisited s' rest with
          | none => none
          | some (sFinal, visited) => some (sFinal, s :: visited)

/-- The ordered sequence of lifecycle events delivered to `SbEventHandle` when
    executing `plan` for incoming event `ev`. -/
def TransitionPlan.delivered (plan : TransitionPlan) (ev : LifecycleEvent) :
    List LifecycleEvent :=
  if plan.deliverOriginal then
    plan.synthesized ++ [ev]
  else
    plan.synthesized

/-- Whether `DispatchAndDelete()` should keep servicing the event loop (`true`)
    or exit (`false`). -/
def TransitionPlan.keepRunning (plan : TransitionPlan) (ev : LifecycleEvent) :
    Bool :=
  !plan.stopUnstarted && !(plan.deliverOriginal && ev == .stop)

/-- Executes a single planner step `(s, ev)` under the `starboard/event.h`
    contract, returning `some s'` with the resulting state, or `none` if any
    delivered event violates `legalEdge` or `stopUnstarted` is misused. -/
def runStep (planner : AppState → LifecycleEvent → TransitionPlan)
    (s : AppState) (ev : LifecycleEvent) : Option AppState :=
  let plan := planner s ev
  if plan.stopUnstarted then
    if s == .unstarted && ev == .stop &&
        plan.synthesized.isEmpty && !plan.deliverOriginal then
      some .stopped
    else
      none
  else
    (runEdgesVisited s (plan.delivered ev)).map Prod.fst

/-- Runs an arbitrary sequence of incoming platform lifecycle events starting
    from `s`, returning the final state and full log of events delivered to
    `SbEventHandle` (or `none` if any step violates `legalEdge`). -/
def runTrace (planner : AppState → LifecycleEvent → TransitionPlan) :
    AppState → List LifecycleEvent → Option (AppState × List LifecycleEvent)
  | s, [] => some (s, [])
  | s, ev :: rest =>
      match runStep planner s ev with
      | none => none
      | some s' =>
          match runTrace planner s' rest with
          | none => none
          | some (sFinal, log) =>
              some (sFinal, (planner s ev).delivered ev ++ log)

/-- Visibility/suspension depth of the four active (post-launch, pre-stop)
    states: `started (0) < blurred (1) < concealed (2) < frozen (3)`. -/
def activeDepth : AppState → Option Nat
  | .started   => some 0
  | .blurred   => some 1
  | .concealed => some 2
  | .frozen    => some 3
  | _          => none

/-- Independent specification of the target state that `DispatchAndDelete()`
    must reach for `(s, ev)`:
    - `stopped` is absorbing.
    - `unstarted` responds only to `preload`, `start`, and `stop`.
    - Active states move monotonically along `started < blurred < concealed <
      frozen`: downward events (`blur`, `conceal`, `freeze`) only deepen
      suspension; upward events (`unfreeze`, `reveal`, `focus`, and post-launch
      `start`) only wake toward `started`; `stop` terminates to `stopped`. -/
def expectedTargetState (s : AppState) (ev : LifecycleEvent) : AppState :=
  match s, ev with
  | .stopped,   _         => .stopped
  | .unstarted, .preload  => .concealed
  | .unstarted, .start    => .started
  | .unstarted, .stop     => .stopped
  | .unstarted, _         => .unstarted
  | _,          .preload  => s
  | _,          .stop     => .stopped
  | _,          .start    => .started
  | _,          .focus    => .started
  | _,          .reveal   =>
      match activeDepth s with
      | some d => if d > 1 then .blurred else s
      | none => s
  | _,          .unfreeze =>
      match activeDepth s with
      | some d => if d > 2 then .concealed else s
      | none => s
  | _,          .blur     =>
      match activeDepth s with
      | some d => if d < 1 then .blurred else s
      | none => s
  | _,          .conceal  =>
      match activeDepth s with
      | some d => if d < 2 then .concealed else s
      | none => s
  | _,          .freeze   =>
      match activeDepth s with
      | some d => if d < 3 then .frozen else s
      | none => s

/-- The 10 safety and liveness laws that any valid Starboard application
    lifecycle planner must satisfy. -/
structure AppLifecyclePhysics
    (planner : AppState → LifecycleEvent → TransitionPlan) : Prop where
  /-- 1. Every arbitrary sequence of incoming events from any state executes
      without ever violating a `starboard/event.h` transition edge. -/
  trace_only_follows_legal_edges :
      ∀ (s : AppState) (trace : List LifecycleEvent),
        (runTrace planner s trace).isSome = true

  /-- 2. Over any execution starting from `unstarted`, `Start` and `Preload`
      together are delivered to `SbEventHandle` at most once. -/
  init_event_delivered_at_most_once :
      ∀ (trace : List LifecycleEvent) (sFinal : AppState)
        (log : List LifecycleEvent),
        runTrace planner .unstarted trace = some (sFinal, log) →
        log.countP (fun e => e == .start || e == .preload) ≤ 1

  /-- 3. Once `stopped`, no further events are ever delivered and state stays
      `stopped` forever. -/
  nothing_after_stop :
      ∀ (trace : List LifecycleEvent),
        runTrace planner .stopped trace = some (.stopped, [])

  /-- 4. Every `(s, ev)` transitions cleanly to `expectedTargetState s ev`
      (which by induction determines every multi-event trace as well, since
      transitions depend only on the current state and incoming event). -/
  valid_requests_reach_target :
      ∀ (s : AppState) (ev : LifecycleEvent),
        runStep planner s ev = some (expectedTargetState s ev)

  /-- 5. `keepRunning` returns `false` (exiting the event loop) iff the step
      transitions from a non-`stopped` state into `stopped`. -/
  stops_loop_iff_entering_stopped :
      ∀ (s : AppState) (ev : LifecycleEvent),
        (planner s ev).keepRunning ev =
          !(s != .stopped && expectedTargetState s ev == .stopped)

  /-- 6. Every real transition (except `stop` while `unstarted`, which delivers
      nothing, and post-launch `start`, which translates to `focus`) delivers
      the original `Event` so its `data` (e.g. `SbEventStartData`),
      `destructor`/`EventHandledCallback`, `wake_or_stop_epoch`, and
      `error_level` are preserved. -/
  real_transition_delivers_original_event :
      ∀ (s : AppState) (ev : LifecycleEvent),
        expectedTargetState s ev ≠ s →
        !(s == .unstarted && ev == .stop) →
        !(s != .unstarted && ev == .start) →
        (planner s ev).deliverOriginal = true

  /-- 7. No-op requests emit nothing (guaranteeing e.g. that a no-op `Freeze`
      never triggers `ShouldSuspendAfterFreeze()`). -/
  noop_emits_nothing :
      ∀ (s : AppState) (ev : LifecycleEvent),
        expectedTargetState s ev = s → planner s ev = {}

  /-- 8. Stopping while `unstarted` delivers no events to `SbEventHandle`. -/
  unstarted_stop_delivers_nothing :
      (planner .unstarted .stop).delivered .stop = []

  /-- 9. Every plan emits at most 3 synthesized events (the longest transitions
      across the 4-level active ladder are `started` + `stop`, which synthesizes
      `blur`, `conceal`, `freeze` before `stop`, and `frozen` + `start`, which
      synthesizes `unfreeze`, `reveal`, `focus`). -/
  synthesized_events_bounded :
      ∀ (s : AppState) (ev : LifecycleEvent),
        (planner s ev).synthesized.length ≤ 3

  /-- 10. A single step never revisits a state along its delivered sequence. -/
  no_revisited_states :
      ∀ (s : AppState) (ev : LifecycleEvent),
        ∃ sFinal visited,
          runEdgesVisited s ((planner s ev).delivered ev) =
            some (sFinal, visited) ∧
          visited.Nodup

end Starboard.AppLifecycle
