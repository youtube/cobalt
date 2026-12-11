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

// Measures destroying a DRM system with no open sessions.
// TODO(b/583853432): Also measure destroying a DRM system with open sessions,
// as when a playback ends, once there are session benchmarks.
void BM_DrmDestroySystem(::benchmark::State& state, const char* key_system) {
  // Untimed; also warms up (see IsDrmKeySystemSupported()).
  if (!IsDrmKeySystemSupported(key_system)) {
    state.SkipWithMessage("Key system is not supported");
    return;
  }

  for (auto _ : state) {
    // Not timed.
    SbDrmSystem drm_system = CreateBenchmarkDrmSystem(key_system);
    if (!SbDrmSystemIsValid(drm_system)) {
      state.SkipWithError("SbDrmCreateSystem failed");
      break;
    }

    auto start_time = std::chrono::steady_clock::now();
    SbDrmDestroySystem(drm_system);
    auto end_time = std::chrono::steady_clock::now();

    std::chrono::duration<double> elapsed = end_time - start_time;
    state.SetIterationTime(elapsed.count());
  }
}

// Explicit iteration counts bound total runtime and provide a uniform 20-sample
// run across platforms, since every iteration also runs the untimed
// SbDrmCreateSystem().
[[maybe_unused]] const bool kRegistered =
    RegisterDrmBenchmarks("BM_DrmDestroySystem",
                          BM_DrmDestroySystem,
                          [](::benchmark::internal::Benchmark* benchmark) {
                            benchmark->UseManualTime()
                                ->Unit(::benchmark::kMicrosecond)
                                ->Iterations(20);
                          });

}  // namespace
}  // namespace starboard
