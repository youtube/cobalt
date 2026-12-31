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

#include "cobalt/memory/starboard_os_signal_evaluator.h"

#include <utility>

#include "base/check.h"
#include "base/check_deref.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/memory_pressure_listener.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "components/memory_pressure/multi_source_memory_pressure_monitor.h"

namespace cobalt::memory {
namespace {

// Tracks the single active StarboardOsSignalEvaluator across threads so
// Starboard's event thread can safely dispatch or post low-memory signals to
// the evaluator's owning sequence without racing destruction.
struct ActiveEvaluatorState {
  base::Lock lock;
  raw_ptr<StarboardOsSignalEvaluator> evaluator GUARDED_BY(lock) = nullptr;
  scoped_refptr<base::SequencedTaskRunner> task_runner GUARDED_BY(lock);
  base::WeakPtr<StarboardOsSignalEvaluator> weak_ptr GUARDED_BY(lock);
};

ActiveEvaluatorState& GetActiveEvaluatorState() {
  static base::NoDestructor<ActiveEvaluatorState> state;
  return *state;
}

}  // namespace

StarboardOsSignalEvaluator::StarboardOsSignalEvaluator(
    ::memory_pressure::MultiSourceMemoryPressureMonitor* monitor)
    : ::memory_pressure::SystemMemoryPressureEvaluator(
          CHECK_DEREF(monitor).CreateVoter()),
      monitor_(monitor) {
  CHECK(base::SequencedTaskRunner::HasCurrentDefault());

  auto& state = GetActiveEvaluatorState();
  base::AutoLock auto_lock(state.lock);
  DCHECK(!state.evaluator);
  state.evaluator = this;
  state.task_runner = base::SequencedTaskRunner::GetCurrentDefault();
  state.weak_ptr = weak_ptr_factory_.GetWeakPtr();
}

StarboardOsSignalEvaluator::~StarboardOsSignalEvaluator() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto& state = GetActiveEvaluatorState();
  base::AutoLock auto_lock(state.lock);
  if (state.evaluator == this) {
    state.evaluator = nullptr;
    state.task_runner.reset();
    state.weak_ptr.reset();
  }
}

// static
bool StarboardOsSignalEvaluator::TryHandleLowMemory(
    base::OnceClosure on_dispatched) {
  StarboardOsSignalEvaluator* same_sequence_evaluator = nullptr;
  scoped_refptr<base::SequencedTaskRunner> target_runner;
  base::WeakPtr<StarboardOsSignalEvaluator> target_weak_ptr;

  {
    auto& state = GetActiveEvaluatorState();
    base::AutoLock auto_lock(state.lock);
    if (!state.evaluator || !state.task_runner) {
      return false;
    }
    if (state.task_runner->RunsTasksInCurrentSequence()) {
      // Safe after releasing |state.lock| because ~StarboardOsSignalEvaluator()
      // is affine to this exact sequence.
      same_sequence_evaluator = state.evaluator;
    } else {
      target_runner = state.task_runner;
      target_weak_ptr = state.weak_ptr;
    }
  }

  if (same_sequence_evaluator) {
    same_sequence_evaluator->OnLowMemory(std::move(on_dispatched));
    return true;
  }

  target_runner->PostTask(
      FROM_HERE,
      base::BindOnce(
          base::IgnoreResult(&StarboardOsSignalEvaluator::OnLowMemory),
          std::move(target_weak_ptr), std::move(on_dispatched)));
  return true;
}

bool StarboardOsSignalEvaluator::OnLowMemory(base::OnceClosure on_dispatched) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!monitor_->TryPrepareOneShotSignal(
          base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL)) {
    VLOG(1) << "StarboardOsSignalEvaluator: Suppressed duplicate low-memory "
               "signal under adaptive backoff.";
    return false;
  }

  const uint64_t dispatches_before = monitor_->dispatch_count();

  SetCurrentVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_CRITICAL);
  SendCurrentVote(/*notify=*/true);

  // Starboard low-memory events are one-shot notifications with no explicit
  // recovery signal, so clear the vote immediately to avoid a sticky vote.
  SetCurrentVote(base::MemoryPressureListener::MEMORY_PRESSURE_LEVEL_NONE);
  SendCurrentVote(/*notify=*/false);

  if (monitor_->dispatch_count() == dispatches_before) {
    VLOG(1) << "StarboardOsSignalEvaluator: Suppressed duplicate low-memory "
               "signal under adaptive backoff.";
    return false;
  }

  if (on_dispatched) {
    std::move(on_dispatched).Run();
  }
  return true;
}

}  // namespace cobalt::memory
