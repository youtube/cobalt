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

#include <string>

#include "starboard/media.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

struct AudioConfigurationBenchmarkConfig {
  const char* name;
  bool query_all_outputs;
};

constexpr AudioConfigurationBenchmarkConfig
    kAudioConfigurationBenchmarkConfigs[] = {
        {"PrimaryOutput", false},
        {"AllOutputs", true},
};

void BM_MediaGetAudioConfiguration(::benchmark::State& state,
                                   AudioConfigurationBenchmarkConfig config) {
  const int total_outputs = SbMediaGetAudioOutputCount();
  if (total_outputs <= 0) {
    state.SkipWithMessage("No audio outputs available");
    return;
  }

  const int output_count = config.query_all_outputs ? total_outputs : 1;
  bool any_supported = false;
  for (int i = 0; i < output_count; ++i) {
    SbMediaAudioConfiguration warmup = {};
    if (SbMediaGetAudioConfiguration(i, &warmup)) {
      any_supported = true;
    }
  }
  if (!any_supported) {
    state.SkipWithMessage(
        config.query_all_outputs
            ? "SbMediaGetAudioConfiguration returned false for all outputs"
            : "SbMediaGetAudioConfiguration(0) returned false");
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

  if (config.query_all_outputs) {
    state.counters["outputs"] = output_count;
  }
}

[[maybe_unused]] const bool kBenchmarksRegistered = [] {
  for (const auto& config : kAudioConfigurationBenchmarkConfigs) {
    ::benchmark::RegisterBenchmark(
        std::string("BM_MediaGetAudioConfiguration/") + config.name,
        BM_MediaGetAudioConfiguration, config)
        ->UseRealTime()
        ->Unit(::benchmark::kMicrosecond);
  }
  return true;
}();

}  // namespace
}  // namespace starboard
