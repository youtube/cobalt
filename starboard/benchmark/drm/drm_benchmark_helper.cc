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

#include "starboard/benchmark/drm/drm_benchmark_helper.h"

#include <atomic>
#include <string>

#include "starboard/shared/starboard/drm/drm_test_helpers.h"

namespace starboard {
namespace {

std::atomic<bool> g_has_created_drm_system{false};

}  // namespace

SbDrmSystem CreateBenchmarkDrmSystem(const char* key_system) {
  SbDrmSystem drm_system = CreateDummyDrmSystem(key_system);
  if (SbDrmSystemIsValid(drm_system)) {
    g_has_created_drm_system = true;
  }
  return drm_system;
}

bool HasCreatedDrmSystem() {
  return g_has_created_drm_system;
}

<<<<<<< ours
bool RegisterDrmBenchmarks(const char* name,
                           DrmBenchmarkFunction function,
                           void (*configure)(::benchmark::Benchmark*)) {
=======
bool RegisterDrmBenchmarks(std::string_view name,
                           DrmBenchmarkFunction function,
                           ConfigureBenchmarkFunction configure) {
>>>>>>> theirs
  for (const DrmBenchmarkKeySystem& key_system : kDrmBenchmarkKeySystems) {
    configure(::benchmark::RegisterBenchmark(
        std::string(name).append("/").append(key_system.name), function,
        key_system.key_system));
  }
  return true;
}

bool IsDrmKeySystemSupported(const char* key_system) {
  SbDrmSystem drm_system = CreateBenchmarkDrmSystem(key_system);
  if (!SbDrmSystemIsValid(drm_system)) {
    return false;
  }
  SbDrmDestroySystem(drm_system);
  return true;
}

}  // namespace starboard
