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

constexpr int kMaxAudioConfigurations = 32;

int QueryAllAudioConfigurations() {
  int valid_outputs = 0;
  for (int i = 0; i < kMaxAudioConfigurations; ++i) {
    SbMediaAudioConfiguration configuration = {};
    bool ok = SbMediaGetAudioConfiguration(i, &configuration);
    ::benchmark::DoNotOptimize(ok);
    ::benchmark::DoNotOptimize(configuration);
    if (!ok) {
      break;
    }
    ++valid_outputs;
  }
  return valid_outputs;
}

void BM_MediaGetAudioConfigurationPrimaryOutput(::benchmark::State& state) {
  SbMediaAudioConfiguration warmup = {};
  if (!SbMediaGetAudioConfiguration(0, &warmup)) {
    state.SkipWithMessage("SbMediaGetAudioConfiguration(0) returned false");
    return;
  }

  for (auto _ : state) {
    SbMediaAudioConfiguration configuration = {};
    bool ok = SbMediaGetAudioConfiguration(0, &configuration);
    ::benchmark::DoNotOptimize(ok);
    ::benchmark::DoNotOptimize(configuration);
    if (!ok) {
      state.SkipWithError("SbMediaGetAudioConfiguration(0) returned false");
      break;
    }
  }
}

void BM_MediaGetAudioConfigurationAllOutputs(::benchmark::State& state) {
  const int expected_outputs = QueryAllAudioConfigurations();
  if (expected_outputs == 0) {
    state.SkipWithMessage(
        "SbMediaGetAudioConfiguration returned false for all outputs");
    return;
  }

  for (auto _ : state) {
    int valid_outputs = QueryAllAudioConfigurations();
    if (valid_outputs != expected_outputs) {
      state.SkipWithError(
          "SbMediaGetAudioConfiguration output count changed during benchmark");
      break;
    }
  }

  if (!state.skipped()) {
    state.counters["outputs"] = expected_outputs;
  }
}

// Warmup primes platform caches before timing; UseRealTime() captures
// wall-clock time including blocking OS/logging calls.
[[maybe_unused]] const bool kBenchmarksRegistered = [] {
  ::benchmark::RegisterBenchmark("BM_MediaGetAudioConfiguration/PrimaryOutput",
                                 BM_MediaGetAudioConfigurationPrimaryOutput)
      ->UseRealTime()
      ->Unit(::benchmark::kMicrosecond);
  ::benchmark::RegisterBenchmark("BM_MediaGetAudioConfiguration/AllOutputs",
                                 BM_MediaGetAudioConfigurationAllOutputs)
      ->UseRealTime()
      ->Unit(::benchmark::kMicrosecond);
  return true;
}();

}  // namespace
}  // namespace starboard
