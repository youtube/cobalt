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

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "starboard/media.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

struct MediaCanPlayBenchmarkConfig {
  const char* name;
  const char* mime;
  const char* key_system;
};

constexpr MediaCanPlayBenchmarkConfig kMediaCanPlayBenchmarkConfigs[] = {
    {"SdrAvc1080p",
     "video/mp4; codecs=\"avc1.64002a\"; width=1920; height=1080; "
     "framerate=30; bitrate=20000000",
     ""},
    {"SdrVp9_4K",
     "video/webm; codecs=\"vp9\"; width=3840; height=2160; framerate=60; "
     "bitrate=20000000",
     ""},
    {"SdrAv1_1080p",
     "video/mp4; codecs=\"av01.0.08M.08\"; width=1920; height=1080; "
     "framerate=30; bitrate=10000000",
     ""},
    {"HdrVp9_4K",
     "video/webm; codecs=\"vp09.02.51.10.01.09.16.09.00\"; width=3840; "
     "height=2160; framerate=60; bitrate=40000000",
     ""},
    {"HdrAv1_4K",
     "video/mp4; codecs=\"av01.0.12M.10.0.110.09.16.09.0\"; width=3840; "
     "height=2160; framerate=60; bitrate=40000000",
     ""},
    {"AudioAacStereo",
     "audio/mp4; codecs=\"mp4a.40.2\"; channels=2; bitrate=128000", ""},
    {"AudioOpusStereo",
     "audio/webm; codecs=\"opus\"; channels=2; bitrate=128000", ""},
    {"DrmAvc1080pWidevine",
     "video/mp4; codecs=\"avc1.64002a\"; width=1920; height=1080; "
     "framerate=30; bitrate=20000000",
     "com.widevine.alpha"},
    {"DrmAudioAacWidevine",
     "audio/mp4; codecs=\"mp4a.40.2\"; channels=2; bitrate=128000",
     "com.widevine.alpha"},
};

void WarmUpCapabilityCache(const MediaCanPlayBenchmarkConfig& config) {
  SbMediaSupportType warmup =
      SbMediaCanPlayMimeAndKeySystem(config.mime, config.key_system);
  ::benchmark::DoNotOptimize(warmup);
}

// Appends a unique `bench_id` attribute to miss MimeSupportabilityCache
// (KeySystemSupportabilityCache stays warm on platforms that enable it).
std::vector<std::string> BuildCacheBustingMimes(std::string_view base_mime,
                                                size_t count) {
  static std::atomic<uint64_t> next_bench_id{0};
  std::vector<std::string> unique_mimes;
  unique_mimes.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const uint64_t id = next_bench_id.fetch_add(1, std::memory_order_relaxed);
    unique_mimes.push_back(std::string(base_mime) +
                           "; bench_id=" + std::to_string(id));
  }
  return unique_mimes;
}

void BM_MediaCanPlayMimeAndKeySystem_Cached(
    ::benchmark::State& state,
    MediaCanPlayBenchmarkConfig config) {
  WarmUpCapabilityCache(config);

  for (auto _ : state) {
    SbMediaSupportType support =
        SbMediaCanPlayMimeAndKeySystem(config.mime, config.key_system);
    ::benchmark::DoNotOptimize(support);
  }
}

void BM_MediaCanPlayMimeAndKeySystem_Uncached(
    ::benchmark::State& state,
    MediaCanPlayBenchmarkConfig config) {
  WarmUpCapabilityCache(config);

  const std::vector<std::string> unique_mimes = BuildCacheBustingMimes(
      config.mime, static_cast<size_t>(state.max_iterations));

  size_t index = 0;
  for (auto _ : state) {
    const std::string& mime = unique_mimes[index++];
    auto start_time = std::chrono::steady_clock::now();
    SbMediaSupportType support =
        SbMediaCanPlayMimeAndKeySystem(mime.c_str(), config.key_system);
    auto end_time = std::chrono::steady_clock::now();
    ::benchmark::DoNotOptimize(support);

    auto elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(
        end_time - start_time);
    state.SetIterationTime(elapsed.count());
  }
}

constexpr int kUncachedIterations = 200;

[[maybe_unused]] const bool kBenchmarksRegistered = [] {
  for (const auto& config : kMediaCanPlayBenchmarkConfigs) {
    ::benchmark::RegisterBenchmark(
        std::string("BM_MediaCanPlayMimeAndKeySystem_Cached/") + config.name,
        [config](::benchmark::State& state) {
          BM_MediaCanPlayMimeAndKeySystem_Cached(state, config);
        })
        ->UseRealTime()
        ->Unit(::benchmark::kMicrosecond);
    ::benchmark::RegisterBenchmark(
        std::string("BM_MediaCanPlayMimeAndKeySystem_Uncached/") + config.name,
        [config](::benchmark::State& state) {
          BM_MediaCanPlayMimeAndKeySystem_Uncached(state, config);
        })
        ->UseManualTime()
        ->Unit(::benchmark::kMicrosecond)
        ->Iterations(kUncachedIterations);
  }
  return true;
}();

}  // namespace
}  // namespace starboard
