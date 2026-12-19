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

#ifndef STARBOARD_BENCHMARK_DRM_DRM_BENCHMARK_HELPER_H_
#define STARBOARD_BENCHMARK_DRM_DRM_BENCHMARK_HELPER_H_

#include <string_view>

#include "starboard/drm.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {

// A DRM key system measured by the DRM benchmarks. |name| is the suffix of the
// benchmark names, e.g. "BM_DrmCreateSystem/Widevine".
struct DrmBenchmarkKeySystem {
  std::string_view name;
  const char* key_system;
};

// Every DRM key system measured by the DRM benchmarks, registered in this order
// by RegisterDrmBenchmarks(), so that all SbDrm benchmarks cover the same key
// systems. Key systems the platform does not support are skipped.
//
// "com.youtube.widevine.l3" selects software Widevine on Android and is also
// supported on tvOS. It's first because it's the most widely supported (see
// BM_DrmCreateSystemCold).
// "com.widevine.alpha" is what Cobalt requests (Widevine L1 on Android).
// "com.youtube.playready" is PlayReady and
// "com.youtube.fairplay" is Apple TV's platform DRM, both under the names the
// NPLB DRM tests use.
inline constexpr DrmBenchmarkKeySystem kDrmBenchmarkKeySystems[] = {
    {"WidevineL3", "com.youtube.widevine.l3"},
    {"Widevine", "com.widevine.alpha"},
    {"PlayReady", "com.youtube.playready"},
    {"FairPlay", "com.youtube.fairplay"},
};

// A DRM benchmark, which measures |key_system|.
using DrmBenchmarkFunction = void (*)(::benchmark::State& state,
                                      const char* key_system);

// Configures a registered benchmark: its timing mode, unit and iteration count.
using ConfigureBenchmarkFunction = void (*)(::benchmark::internal::Benchmark*);

// Registers |function| as "<name>/<key system name>" for each key system in
// kDrmBenchmarkKeySystems, in order, and calls |configure| on each registered
// benchmark to set its timing mode, unit and iteration count. Always returns
// true, so that it can initialize a namespace-scope constant and register at
// static initialization, like BENCHMARK_CAPTURE().
<<<<<<< ours
bool RegisterDrmBenchmarks(const char* name,
                           DrmBenchmarkFunction function,
                           void (*configure)(::benchmark::Benchmark*));
=======
bool RegisterDrmBenchmarks(std::string_view name,
                           DrmBenchmarkFunction function,
                           ConfigureBenchmarkFunction configure);
>>>>>>> theirs

// Creates a DRM system for |key_system| whose callbacks do nothing. If that
// succeeds, also records that this process has created a DRM system (see
// HasCreatedDrmSystem()).
SbDrmSystem CreateBenchmarkDrmSystem(const char* key_system);

// Whether CreateBenchmarkDrmSystem() has successfully created a DRM system in
// this process. The first DRM system in a process also pays one-time costs,
// such as loading the platform's DRM classes and connecting to its DRM service.
bool HasCreatedDrmSystem();

// Whether the platform supports |key_system|, found by creating and destroying
// a DRM system. Benchmarks call it before timing anything, so it also serves as
// the warm-up that keeps the one-time costs above out of their measurements.
bool IsDrmKeySystemSupported(const char* key_system);

}  // namespace starboard

#endif  // STARBOARD_BENCHMARK_DRM_DRM_BENCHMARK_HELPER_H_
