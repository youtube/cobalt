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

#include "starboard/media.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

// Measures steady-state wall-clock latency of SbMediaGetAudioConfiguration()
// for the primary audio output (index 0).
void BM_MediaGetAudioConfiguration_PrimaryOutput(::benchmark::State& state) {
  if (SbMediaGetAudioOutputCount() <= 0) {
    state.SkipWithMessage("No audio outputs available");
    return;
  }

  // Warm up one-time platform capability caches (e.g. Android
  // MediaCapabilitiesCache) outside the timed loop so measurements reflect
  // steady-state latency and stay order-independent.
  SbMediaAudioConfiguration warmup = {};
  bool warmup_ok = SbMediaGetAudioConfiguration(0, &warmup);
  ::benchmark::DoNotOptimize(warmup_ok);
  ::benchmark::DoNotOptimize(warmup);
  if (!warmup_ok) {
    state.SkipWithMessage("SbMediaGetAudioConfiguration(0) returned false");
    return;
  }

  for (auto _ : state) {
    SbMediaAudioConfiguration configuration = {};
    bool ok = SbMediaGetAudioConfiguration(0, &configuration);
    ::benchmark::DoNotOptimize(ok);
    ::benchmark::DoNotOptimize(configuration);
  }
}

// Measures steady-state wall-clock latency of querying
// SbMediaGetAudioConfiguration() across every audio output reported by
// SbMediaGetAudioOutputCount(), matching callers that scan all outputs.
void BM_MediaGetAudioConfiguration_AllOutputs(::benchmark::State& state) {
  const int output_count = SbMediaGetAudioOutputCount();
  if (output_count <= 0) {
    state.SkipWithMessage("No audio outputs available");
    return;
  }

  // Warm up one-time platform capability caches across all output indices.
  bool any_supported = false;
  for (int i = 0; i < output_count; ++i) {
    SbMediaAudioConfiguration warmup = {};
    bool warmup_ok = SbMediaGetAudioConfiguration(i, &warmup);
    ::benchmark::DoNotOptimize(warmup_ok);
    ::benchmark::DoNotOptimize(warmup);
    any_supported = any_supported || warmup_ok;
  }
  if (!any_supported) {
    state.SkipWithMessage(
        "SbMediaGetAudioConfiguration returned false for all outputs");
    return;
  }

  for (auto _ : state) {
    for (int i = 0; i < output_count; ++i) {
      SbMediaAudioConfiguration configuration = {};
      bool ok = SbMediaGetAudioConfiguration(i, &configuration);
      ::benchmark::DoNotOptimize(ok);
      ::benchmark::DoNotOptimize(configuration);
    }
  }

  state.counters["outputs"] = output_count;
}

// Use wall-clock time because callers block for the full call, which may
// include IPC, locking, or JNI overhead rather than pure CPU time.
BENCHMARK(BM_MediaGetAudioConfiguration_PrimaryOutput)
    ->UseRealTime()
    ->Unit(::benchmark::kMicrosecond);

BENCHMARK(BM_MediaGetAudioConfiguration_AllOutputs)
    ->UseRealTime()
    ->Unit(::benchmark::kMicrosecond);

}  // namespace
}  // namespace starboard
