# Starboard Lean 4 Formal Verification Prototype

This directory contains a Lean 4 formal specification of Starboard's 6-state x
9-event application lifecycle contract (defined in `starboard/event.h` and
implemented by `starboard::Application`), a Lean 4 implementation of that state
machine, and machine-checked proofs verifying that the Lean implementation
satisfies the specification.

## Layout and Review Boundary

Files are split by trust boundary:

- **Trusted specification, serializer, and C++ bridge (human-audited):**
  - `app_lifecycle/trusted/Types.lean`: `AppState`, `LifecycleEvent`, and
    `TransitionPlan`.
  - `app_lifecycle/trusted/Spec.lean`: The `starboard/event.h` legal edge
    relation (`legalEdge`), execution semantics (`runStep`, `runTrace`),
    expected target state (`expectedTargetState`), and the 10 laws in
    `AppLifecyclePhysics`.
  - `app_lifecycle/trusted/EmitCpp.lean`: C++17 table generator (`emitTables`)
    that requires proofs of the `Spec.lean` laws as parameters.
  - `app_lifecycle/trusted/Main.lean`: Entrypoint that passes `Machine.lean`'s
    implementation and `Proofs.lean`'s proofs into `emitTables`.
  - `../app_lifecycle_types.h` and `../app_lifecycle_lookup.h`: Hand-written
    C++17 types (`State`, `Event`, `TransitionPlan`) and bounds-checked
    `constexpr` lookup functions (`LookupPlan`, `LookupNextState`).
  - `lean-toolchain`, `verify.sh`, and `.github/workflows/lean_verify.yaml`:
    Toolchain pinning, import isolation, `--trust=0`, theorem/axiom checks, and
    table parity.
- **Untrusted model, proofs, and generated data (machine-checked):**
  - `app_lifecycle/Machine.lean`: Pure implementation of `plan` and
    `atomicNextState`.
  - `app_lifecycle/Proofs.lean`: Machine-checked proofs of
    `machine_satisfies_physics : AppLifecyclePhysics plan` and
    `atomicNextState_eq_legalEdge`.
  - `../generated/app_lifecycle_tables.h`: Precomputed 6-state x 9-event C++17
    lookup tables emitted by `verify.sh --update`.

`trusted/Types.lean` and `trusted/Spec.lean` do not import `Machine.lean` or
`Proofs.lean`; `AppLifecyclePhysics` is parameterized over an abstract `planner`
function that `Proofs.lean` instantiates with `Machine.plan`.

## What Is Proved

`Proofs.lean` proves that `Machine.atomicNextState` matches `legalEdge` on all
54 `(AppState, LifecycleEvent)` pairs and that `Machine.plan` satisfies all 10
laws of `AppLifecyclePhysics`:

1. `trace_only_follows_legal_edges`: Every arbitrary-length sequence of
   incoming lifecycle events from any state executes without violating
   `starboard/event.h`.
2. `init_event_delivered_at_most_once`: Starting from `unstarted`, `start` and
   `preload` together are delivered at most once over any trace.
3. `nothing_after_stop`: Once `stopped`, no further events are delivered and
   state remains `stopped`.
4. `valid_requests_reach_target`: Every `(state, event)` reaches
   `expectedTargetState state event`.
5. `stops_loop_iff_entering_stopped`: `keepRunning` returns `false` iff the
   step enters `stopped` from a non-`stopped` state.
6. `real_transition_delivers_original_event`: Non-no-op transitions (except
   `unstarted` `stop` and post-launch `start`) preserve and deliver the
   original event.
7. `noop_emits_nothing`: No-op requests return an empty plan.
8. `unstarted_stop_delivers_nothing`: Stopping while `unstarted` delivers no
   events to `SbEventHandle`.
9. `synthesized_events_bounded`: Every plan synthesizes at most 3 events.
10. `no_revisited_states`: No single step revisits a state along its delivered
    event sequence.

## Running Verification Locally

Run the verification script from the repository root:

```bash
# Uses `lean` from PATH or ~/.cache/cobalt-lean if present:
starboard/shared/starboard/lean/verify.sh

# Downloads the pinned Lean toolchain (verified against its SHA-256) if absent:
starboard/shared/starboard/lean/verify.sh --fetch

# Regenerates starboard/shared/starboard/generated/app_lifecycle_tables.h after
# re-verifying all proofs and axioms:
starboard/shared/starboard/lean/verify.sh --update
```

You can also point to an existing local Lean installation via `LEAN_BIN` (and
`LEAN_STDLIB_DIR` when its stdlib is not adjacent to `bin/lean`).

`verify.sh` enforces:
- Trusted-spec import isolation (`trusted/{Types,Spec,EmitCpp}.lean` never
  import `Machine` or `Proofs`).
- Direct runtime-override/FFI keyword rejection in `Machine.lean` and
  `Proofs.lean`.
- Zero-trust compilation (`--trust=0 -DwarningAsError=true`) of all modules.
- Theorem statement verification (confirming `Proofs.lean` proves the exact
  `Spec.lean` properties for `Machine.lean`, not weaker statements).
- Exact `#print axioms` verification (confirming proofs rely only on standard
  Lean axioms, rejecting custom `axiom` declarations, `sorryAx`, and
  `native_decide` / `Lean.ofReduceBool`).
- Byte-for-byte match between freshly generated output and
  `starboard/shared/starboard/generated/app_lifecycle_tables.h` (or
  regeneration when run with `--update`).

## Runtime Integration

`starboard::Application` keeps the existing C++ lifecycle logic by default.
Pass `--use_verified_app_lifecycle` on the command line to route
`Application::DispatchAndDelete()` and `Application::HandleEventAndUpdateState()`
through the Lean-generated lookup tables. `application_test.cc` runs all
lifecycle tests against both paths.
