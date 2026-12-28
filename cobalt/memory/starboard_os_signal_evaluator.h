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

#ifndef COBALT_MEMORY_STARBOARD_OS_SIGNAL_EVALUATOR_H_
#define COBALT_MEMORY_STARBOARD_OS_SIGNAL_EVALUATOR_H_

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker.h"
#include "components/memory_pressure/system_memory_pressure_evaluator.h"

namespace memory_pressure {
class MultiSourceMemoryPressureMonitor;
}

namespace cobalt::memory {

// Evaluator that routes Starboard kSbEventTypeLowMemory signals into
// MultiSourceMemoryPressureMonitor so platform storms share Cobalt's adaptive
// backoff and growth-gated bypass logic.
//
// Ownership: Owned by CobaltBrowserMainParts for the lifetime of the browser
// main message loop and must be destroyed before
// MultiSourceMemoryPressureMonitor.
//
// Threading: Construction, destruction, and OnLowMemory() are affine to the
// browser UI sequence. TryHandleLowMemory() is thread-safe and posts to the
// evaluator's sequence when invoked from another thread.
class StarboardOsSignalEvaluator
    : public ::memory_pressure::SystemMemoryPressureEvaluator {
 public:
  explicit StarboardOsSignalEvaluator(
      ::memory_pressure::MultiSourceMemoryPressureMonitor* monitor);
  ~StarboardOsSignalEvaluator() override;

  StarboardOsSignalEvaluator(const StarboardOsSignalEvaluator&) = delete;
  StarboardOsSignalEvaluator& operator=(const StarboardOsSignalEvaluator&) =
      delete;

  // Routes a Starboard low-memory event to the active evaluator instance.
  // Returns true if an evaluator is registered (invoking or posting the
  // signal), or false if callers should fall back to direct unthrottled
  // dispatch. When dispatched, |on_dispatched| runs on the evaluator's UI
  // sequence.
  static bool TryHandleLowMemory(
      base::OnceClosure on_dispatched = base::NullCallback());

  // Votes CRITICAL for this one-shot signal, resets the vote back to NONE so
  // the aggregator holds no sticky vote, and runs |on_dispatched| if the
  // monitor dispatched listeners. Returns true when listeners were notified.
  bool OnLowMemory(base::OnceClosure on_dispatched = base::NullCallback());

 private:
  raw_ptr<::memory_pressure::MultiSourceMemoryPressureMonitor> monitor_;
  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<StarboardOsSignalEvaluator> weak_ptr_factory_{this};
};

}  // namespace cobalt::memory

#endif  // COBALT_MEMORY_STARBOARD_OS_SIGNAL_EVALUATOR_H_
