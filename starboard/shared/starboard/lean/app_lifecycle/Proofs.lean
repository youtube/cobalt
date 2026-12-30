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
import trusted.Spec
import Machine

/-!
# Starboard Application Lifecycle Proofs

Machine-checked proof that `Machine.plan` satisfies every law in
`AppLifecyclePhysics` and that `Machine.atomicNextState` matches `legalEdge`.
-/

namespace Starboard.AppLifecycle

/-- `Machine.atomicNextState` coincides with the `starboard/event.h` edge
    relation `legalEdge` on all 54 `(AppState, LifecycleEvent)` pairs. -/
theorem atomicNextState_eq_legalEdge (s : AppState) (ev : LifecycleEvent) :
    atomicNextState s ev = legalEdge s ev := by
  cases s <;> cases ev <;> rfl

/-- Law 4: Single-step target reachability for `Machine.plan`. -/
private theorem plan_reaches_target (s : AppState) (ev : LifecycleEvent) :
    runStep plan s ev = some (expectedTargetState s ev) := by
  cases s <;> cases ev <;> decide

/-- Law 5: `keepRunning` returns `false` iff the step transitions into
    `stopped`. -/
private theorem plan_stops_loop_iff_entering_stopped (s : AppState)
    (ev : LifecycleEvent) :
    (plan s ev).keepRunning ev =
      !(s != .stopped && expectedTargetState s ev == .stopped) := by
  cases s <;> cases ev <;> decide

/-- Law 1: Arbitrary traces from any state obey `starboard/event.h`. -/
private theorem plan_trace_obeys_event_h (s : AppState)
    (trace : List LifecycleEvent) :
    (runTrace plan s trace).isSome = true := by
  induction trace generalizing s with
  | nil => rfl
  | cons ev rest ih =>
      simp only [runTrace, plan_reaches_target s ev]
      have h := ih (expectedTargetState s ev)
      cases htr : runTrace plan (expectedTargetState s ev) rest with
      | none => simp [htr] at h
      | some res => rfl

/-- Helper: once out of `unstarted`, `plan` never delivers `start` or `preload`
    and never returns to `unstarted`. -/
private theorem post_init_no_init_events (s : AppState) (ev : LifecycleEvent)
    (hs : s ≠ .unstarted) :
    expectedTargetState s ev ≠ .unstarted ∧
    ((plan s ev).delivered ev).countP (fun e => e == .start || e == .preload) = 0 := by
  cases s <;> cases ev <;> first | exact absurd rfl hs | decide

/-- Helper: from any non-`unstarted` state, an arbitrary trace delivers zero
    `start`/`preload` events. -/
private theorem post_init_trace_zero_init (s : AppState)
    (trace : List LifecycleEvent) (hs : s ≠ .unstarted)
    (sFinal : AppState) (log : List LifecycleEvent)
    (h : runTrace plan s trace = some (sFinal, log)) :
    log.countP (fun e => e == .start || e == .preload) = 0 := by
  induction trace generalizing s log with
  | nil =>
      simp only [runTrace, Option.some.injEq, Prod.mk.injEq] at h
      rcases h with ⟨_, rfl⟩
      rfl
  | cons ev rest ih =>
      simp only [runTrace, plan_reaches_target s ev] at h
      cases htr : runTrace plan (expectedTargetState s ev) rest with
      | none => simp [htr] at h
      | some res =>
          rcases res with ⟨s', restLog⟩
          simp only [htr, Option.some.injEq, Prod.mk.injEq] at h
          rcases h with ⟨rfl, rfl⟩
          have ⟨hNextNe, hStepZero⟩ := post_init_no_init_events s ev hs
          have hRestZero := ih (expectedTargetState s ev) hNextNe restLog htr
          rw [List.countP_append, hStepZero, hRestZero]

/-- Helper: a single step from `unstarted` delivers at most one init event, and
    if it stays in `unstarted` it delivers zero. -/
private theorem unstarted_step_init_bound (ev : LifecycleEvent) :
    (expectedTargetState .unstarted ev = .unstarted ∧
      ((plan .unstarted ev).delivered ev).countP
        (fun e => e == .start || e == .preload) = 0) ∨
    (expectedTargetState .unstarted ev ≠ .unstarted ∧
      ((plan .unstarted ev).delivered ev).countP
        (fun e => e == .start || e == .preload) ≤ 1) := by
  cases ev <;> decide

/-- Law 2: Starting from `unstarted`, `Start` and `Preload` together are
    delivered at most once over any arbitrary trace. -/
private theorem plan_init_at_most_once (trace : List LifecycleEvent)
    (sFinal : AppState) (log : List LifecycleEvent)
    (h : runTrace plan .unstarted trace = some (sFinal, log)) :
    log.countP (fun e => e == .start || e == .preload) ≤ 1 := by
  induction trace generalizing log with
  | nil =>
      simp only [runTrace, Option.some.injEq, Prod.mk.injEq] at h
      rcases h with ⟨_, rfl⟩
      decide
  | cons ev rest ih =>
      simp only [runTrace, plan_reaches_target .unstarted ev] at h
      cases htr : runTrace plan (expectedTargetState .unstarted ev) rest with
      | none => simp [htr] at h
      | some res =>
          rcases res with ⟨s', restLog⟩
          simp only [htr, Option.some.injEq, Prod.mk.injEq] at h
          rcases h with ⟨rfl, rfl⟩
          rw [List.countP_append]
          rcases unstarted_step_init_bound ev with ⟨hStay, hZero⟩ | ⟨hLeave, hLe⟩
          · rw [hStay] at htr
            have hRest := ih restLog htr
            omega
          · have hRest := post_init_trace_zero_init
              (expectedTargetState .unstarted ev) rest hLeave s' restLog htr
            omega

/-- Law 3: Once `stopped`, no further events are delivered and state stays
    `stopped` forever. -/
private theorem plan_nothing_after_stop (trace : List LifecycleEvent) :
    runTrace plan .stopped trace = some (.stopped, []) := by
  induction trace with
  | nil => rfl
  | cons ev rest ih =>
      have hStep : runStep plan .stopped ev = some .stopped :=
        plan_reaches_target .stopped ev
      have hDeliv : (plan .stopped ev).delivered ev = [] := by
        cases ev <;> rfl
      simp [runTrace, hStep, ih, hDeliv]

/-- Law 6: Real transitions (excluding `stop` while `unstarted` and post-launch
    `start`) preserve and deliver the original event. -/
private theorem plan_preserves_original_event (s : AppState)
    (ev : LifecycleEvent) :
    expectedTargetState s ev ≠ s →
    !(s == .unstarted && ev == .stop) →
    !(s != .unstarted && ev == .start) →
    (plan s ev).deliverOriginal = true := by
  cases s <;> cases ev <;> decide

/-- Law 7: No-op requests emit nothing. -/
private theorem plan_noop_emits_nothing (s : AppState) (ev : LifecycleEvent) :
    expectedTargetState s ev = s → plan s ev = {} := by
  cases s <;> cases ev <;> decide

/-- Law 8: Stopping while `unstarted` delivers no events to `SbEventHandle`. -/
private theorem plan_unstarted_stop_delivers_nothing :
    (plan .unstarted .stop).delivered .stop = [] := rfl

/-- Law 9: Every plan emits at most 3 synthesized events. -/
private theorem plan_synthesized_events_bounded (s : AppState)
    (ev : LifecycleEvent) :
    (plan s ev).synthesized.length ≤ 3 := by
  cases s <;> cases ev <;> decide

/-- Law 10: A single step never revisits a state along its delivered
    sequence. -/
private theorem plan_no_revisited_states (s : AppState)
    (ev : LifecycleEvent) :
    ∃ sFinal visited,
      runEdgesVisited s ((plan s ev).delivered ev) = some (sFinal, visited) ∧
      visited.Nodup := by
  cases s <;> cases ev <;> exact ⟨_, _, rfl, by decide⟩

/-- Main verification theorem: `Machine.plan` satisfies every law of
    `AppLifecyclePhysics`. -/
theorem machine_satisfies_physics : AppLifecyclePhysics plan where
  trace_only_follows_legal_edges := plan_trace_obeys_event_h
  init_event_delivered_at_most_once := plan_init_at_most_once
  nothing_after_stop := plan_nothing_after_stop
  valid_requests_reach_target := plan_reaches_target
  stops_loop_iff_entering_stopped := plan_stops_loop_iff_entering_stopped
  real_transition_delivers_original_event := plan_preserves_original_event
  noop_emits_nothing := plan_noop_emits_nothing
  unstarted_stop_delivers_nothing := plan_unstarted_stop_delivers_nothing
  synthesized_events_bounded := plan_synthesized_events_bounded
  no_revisited_states := plan_no_revisited_states

end Starboard.AppLifecycle
