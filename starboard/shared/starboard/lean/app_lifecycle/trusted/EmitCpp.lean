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

/-!
# C++17 Lookup-Table Serializer (Trusted)

Emits the self-contained C++17 header
`starboard/shared/starboard/generated/app_lifecycle_tables.h`, included by
`starboard/shared/starboard/app_lifecycle_lookup.h`.

`emitTables` requires typed proof parameters showing that `planner` satisfies
`AppLifecyclePhysics` and `nextState` equals `legalEdge`, so Lean's kernel
rejects code generation unless `trusted/Main.lean` supplies valid proofs for
the exact functions being tabulated. This module intentionally does not import
`Machine` or `Proofs`.
-/

namespace Starboard.AppLifecycle

/-- Exhaustive `AppState` order matching `starboard::app_lifecycle::State`. -/
private def allStates : List AppState :=
  [.unstarted, .started, .blurred, .concealed, .frozen, .stopped]

/-- Exhaustive `LifecycleEvent` order matching
    `starboard::app_lifecycle::Event`. -/
private def allEvents : List LifecycleEvent :=
  [.preload, .start, .blur, .focus, .conceal, .reveal, .freeze, .unfreeze, .stop]

private def stateEnumName : AppState → String
  | .unstarted => "kUnstarted"
  | .started   => "kStarted"
  | .blurred   => "kBlurred"
  | .concealed => "kConcealed"
  | .frozen    => "kFrozen"
  | .stopped   => "kStopped"

private def eventEnumName : LifecycleEvent → String
  | .preload  => "kPreload"
  | .start    => "kStart"
  | .blur     => "kBlur"
  | .focus    => "kFocus"
  | .conceal  => "kConceal"
  | .reveal   => "kReveal"
  | .freeze   => "kFreeze"
  | .unfreeze => "kUnfreeze"
  | .stop     => "kStop"

private def boolLiteral (b : Bool) : String :=
  if b then "true" else "false"

private def formatPlanCell (ev : LifecycleEvent) : TransitionPlan → String
  | ⟨synthesized, deliverOriginal, stopUnstarted⟩ =>
    let n := synthesized.length
    let items := String.intercalate ", " (synthesized.map eventEnumName)
    s!"        /* {eventEnumName ev} */ " ++
      s!"\{{n}, \{{items}}, " ++
      s!"{boolLiteral deliverOriginal}, {boolLiteral stopUnstarted}},"

private def formatPlanRow
    (planner : AppState → LifecycleEvent → TransitionPlan)
    (s : AppState) : String :=
  let cells := String.intercalate "\n" <|
    allEvents.map (fun ev => formatPlanCell ev (planner s ev))
  s!"    /* {stateEnumName s} */ \{\n{cells}\n    },"

private def formatNextStateCell : Option AppState → String
  | some s' => stateEnumName s'
  | none    => "{}"

private def formatNextStateRow
    (nextState : AppState → LifecycleEvent → Option AppState)
    (s : AppState) : String :=
  let cells := String.intercalate ", " <|
    allEvents.map (fun ev => formatNextStateCell (nextState s ev))
  s!"    /* {stateEnumName s} */ \{{cells}},"

/-- Generates the self-contained C++17 lookup-table header
    `starboard/shared/starboard/generated/app_lifecycle_tables.h`.

    Requires typed proofs that `planner` satisfies `AppLifecyclePhysics`
    (including `synthesized_events_bounded`, which justifies the 3-slot
    `synthesized` array) and that `nextState` coincides with `legalEdge`. -/
def emitTables
    (planner : AppState → LifecycleEvent → TransitionPlan)
    (_physics : AppLifecyclePhysics planner)
    (nextState : AppState → LifecycleEvent → Option AppState)
    (_edgeEq : ∀ s ev, nextState s ev = legalEdge s ev) : String :=
  let planRows := String.intercalate "\n" <|
    allStates.map (formatPlanRow planner)
  let nextRows := String.intercalate "\n" <|
    allStates.map (formatNextStateRow nextState)
  String.intercalate "\n" [
    "// Copyright 2026 The Cobalt Authors. All Rights Reserved.",
    "//",
    "// Licensed under the Apache License, Version 2.0 (the \"License\");",
    "// you may not use this file except in compliance with the License.",
    "// You may obtain a copy of the License at",
    "//",
    "//     http://www.apache.org/licenses/LICENSE-2.0",
    "//",
    "// Unless required by applicable law or agreed to in writing, software",
    "// distributed under the License is distributed on an \"AS IS\" BASIS,",
    "// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.",
    "// See the License for the specific language governing permissions and",
    "// limitations under the License.",
    "",
    "// DO NOT EDIT: Generated from",
    "// starboard/shared/starboard/lean/app_lifecycle/ by",
    "// starboard/shared/starboard/lean/verify.sh --update.",
    "",
    "#ifndef STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_",
    "#define STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_",
    "",
    "#include <optional>",
    "",
    "#include \"starboard/shared/starboard/app_lifecycle_types.h\"",
    "",
    "namespace starboard::app_lifecycle {",
    "",
    "// clang-format off",
    "inline constexpr TransitionPlan kPlans[kStateCount][kEventCount] = {",
    planRows,
    "};",
    "",
    "// Indexed by [state][event]; {} (std::nullopt) means illegal in",
    "// starboard/event.h.",
    "inline constexpr std::optional<State> kNextState[kStateCount][kEventCount] = {",
    nextRows,
    "};",
    "// clang-format on",
    "",
    "}  // namespace starboard::app_lifecycle",
    "",
    "#endif  // STARBOARD_SHARED_STARBOARD_GENERATED_APP_LIFECYCLE_TABLES_H_",
    ""
  ]

end Starboard.AppLifecycle
