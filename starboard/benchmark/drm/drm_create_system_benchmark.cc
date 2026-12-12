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

#include <chrono>

#include "starboard/benchmark/drm/drm_benchmark_helper.h"
#include "starboard/drm.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

// Measures the first DRM system created in the process, which is what the
// first encrypted playback after the app starts pays. Only one key system per
// process can be measured this way, so it takes one sample per run; run it on
// its own several times to collect more. By default it measures Widevine L3,
// the first key system in kDrmBenchmarkKeySystems; if that is unsupported,
// the next supported one is measured, and the rest skip.
void BM_DrmCreateSystemCold(::benchmark::State& state, const char* key_system) {
  if (HasCreatedDrmSystem()) {
    state.SkipWithMessage(
        "A DRM system was already created in this process; run this on its "
        "own, e.g. --benchmark_filter=BM_DrmCreateSystemCold/WidevineL3/");
    return;
  }

  // No IsDrmKeySystemSupported() check here: it would warm up the process.
  for (auto _ : state) {
    auto start_time = std::chrono::steady_clock::now();
    SbDrmSystem drm_system = CreateBenchmarkDrmSystem(key_system);
    auto end_time = std::chrono::steady_clock::now();

    if (!SbDrmSystemIsValid(drm_system)) {
      state.SkipWithMessage("Key system is not supported");
      break;
    }

    std::chrono::duration<double> elapsed = end_time - start_time;
    state.SetIterationTime(elapsed.count());

    // Not timed.
    SbDrmDestroySystem(drm_system);
  }
}

// Measures creating a DRM system once the one-time costs have been paid, which
// is what every encrypted playback after the first one pays.
void BM_DrmCreateSystem(::benchmark::State& state, const char* key_system) {
  // Untimed; also warms up (see IsDrmKeySystemSupported()).
  if (!IsDrmKeySystemSupported(key_system)) {
    state.SkipWithMessage("Key system is not supported");
    return;
  }

  for (auto _ : state) {
    auto start_time = std::chrono::steady_clock::now();
    SbDrmSystem drm_system = CreateBenchmarkDrmSystem(key_system);
    auto end_time = std::chrono::steady_clock::now();

    if (!SbDrmSystemIsValid(drm_system)) {
      state.SkipWithError("SbDrmCreateSystem failed");
      break;
    }

    std::chrono::duration<double> elapsed = end_time - start_time;
    state.SetIterationTime(elapsed.count());

    // Not timed.
    SbDrmDestroySystem(drm_system);
  }
}

// Registered before BM_DrmCreateSystem. Whether it also runs before the
// benchmarks in other files depends on the order those files are linked in, so
// a full run may not get a cold sample; run it on its own to be sure. If
// another benchmark has already created a DRM system, it skips instead.
[[maybe_unused]] const bool kColdRegistered =
    RegisterDrmBenchmarks("BM_DrmCreateSystemCold",
                          BM_DrmCreateSystemCold,
                          [](::benchmark::internal::Benchmark* benchmark) {
                            benchmark->UseManualTime()
                                ->Unit(::benchmark::kMicrosecond)
                                ->Iterations(1);
                          });

// Explicit iteration counts bound total runtime and provide a uniform 20-sample
// run across platforms, since every iteration also runs the untimed
// SbDrmDestroySystem().
[[maybe_unused]] const bool kRegistered =
    RegisterDrmBenchmarks("BM_DrmCreateSystem",
                          BM_DrmCreateSystem,
                          [](::benchmark::internal::Benchmark* benchmark) {
                            benchmark->UseManualTime()
                                ->Unit(::benchmark::kMicrosecond)
                                ->Iterations(20);
                          });

}  // namespace
}  // namespace starboard
