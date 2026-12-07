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

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include "starboard/media.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

struct MediaCanPlayBenchmarkConfig {
  const char* mime;
  const char* key_system;
};

// Representative production capability queries across SDR video, HDR video,
// audio, and DRM. Platforms may return Supported or NotSupported depending on
// device hardware (e.g. Widevine or HDR on Linux vs. Android TV); both are
// valid capability-query outcomes to time.
#define MEDIA_CAN_PLAY_BENCHMARK_CONFIGS(X)                               \
  X(SdrAvc1080p,                                                          \
    "video/mp4; codecs=\"avc1.64002a\"; width=1920; height=1080; "        \
    "framerate=30; bitrate=20000000",                                     \
    "")                                                                   \
  X(SdrVp9_4K,                                                            \
    "video/webm; codecs=\"vp9\"; width=3840; height=2160; framerate=60; " \
    "bitrate=20000000",                                                   \
    "")                                                                   \
  X(SdrAv1_1080p,                                                         \
    "video/mp4; codecs=\"av01.0.08M.08\"; width=1920; height=1080; "      \
    "framerate=30; bitrate=10000000",                                     \
    "")                                                                   \
  X(HdrVp9_4K,                                                            \
    "video/webm; codecs=\"vp09.02.51.10.01.09.16.09.00\"; width=3840; "   \
    "height=2160; framerate=60; bitrate=40000000",                        \
    "")                                                                   \
  X(HdrAv1_4K,                                                            \
    "video/mp4; codecs=\"av01.0.12M.10.0.110.09.16.09.0\"; width=3840; "  \
    "height=2160; framerate=60; bitrate=40000000",                        \
    "")                                                                   \
  X(AudioAacStereo,                                                       \
    "audio/mp4; codecs=\"mp4a.40.2\"; channels=2; bitrate=128000", "")    \
  X(AudioOpusStereo,                                                      \
    "audio/webm; codecs=\"opus\"; channels=2; bitrate=128000", "")        \
  X(DrmAvc1080pWidevine,                                                  \
    "video/mp4; codecs=\"avc1.64002a\"; width=1920; height=1080; "        \
    "framerate=30; bitrate=20000000",                                     \
    "com.widevine.alpha")                                                 \
  X(DrmAudioAacWidevine,                                                  \
    "audio/mp4; codecs=\"mp4a.40.2\"; channels=2; bitrate=128000",        \
    "com.widevine.alpha")

// Measures warm/cached steady-state latency of SbMediaCanPlayMimeAndKeySystem()
// when the same MIME + key system query is repeated.
void BM_MediaCanPlayMimeAndKeySystem_Cached(
    ::benchmark::State& state,
    MediaCanPlayBenchmarkConfig config) {
  // Warm up one-time platform capability caches (e.g. Android MediaCodecList /
  // MimeSupportabilityCache) so steady-state timing is order-independent.
  SbMediaSupportType warmup =
      SbMediaCanPlayMimeAndKeySystem(config.mime, config.key_system);
  ::benchmark::DoNotOptimize(warmup);

  for (auto _ : state) {
    SbMediaSupportType support =
        SbMediaCanPlayMimeAndKeySystem(config.mime, config.key_system);
    ::benchmark::DoNotOptimize(support);
  }
}

// Measures uncached MIME-miss latency of SbMediaCanPlayMimeAndKeySystem() using
// only the public Starboard API. Each iteration queries a MIME string with a
// unique ignored attribute (`bench_id=<id>`), forcing a cache miss in
// MimeSupportabilityCache (which strips `bitrate` but keys on the remaining
// string) while keeping codec, resolution, HDR, and DRM checks identical.
void BM_MediaCanPlayMimeAndKeySystem_Uncached(
    ::benchmark::State& state,
    MediaCanPlayBenchmarkConfig config) {
  static std::atomic<uint64_t> next_bench_id{0};

  // Warm up one-time platform capability initialization (e.g. Android
  // MediaCapabilitiesCache) outside the timed loop so measurements stay
  // repeatable regardless of benchmark execution order.
  SbMediaSupportType warmup =
      SbMediaCanPlayMimeAndKeySystem(config.mime, config.key_system);
  ::benchmark::DoNotOptimize(warmup);

  const size_t iteration_count = static_cast<size_t>(state.max_iterations);
  std::vector<std::string> unique_mimes;
  unique_mimes.reserve(iteration_count);
  for (size_t i = 0; i < iteration_count; ++i) {
    const uint64_t id = next_bench_id.fetch_add(1, std::memory_order_relaxed);
    unique_mimes.push_back(std::string(config.mime) +
                           "; bench_id=" + std::to_string(id));
  }

  size_t index = 0;
  for (auto _ : state) {
    const char* mime = unique_mimes[index++].c_str();
    auto start_time = std::chrono::steady_clock::now();
    SbMediaSupportType support =
        SbMediaCanPlayMimeAndKeySystem(mime, config.key_system);
    auto end_time = std::chrono::steady_clock::now();
    ::benchmark::DoNotOptimize(support);

    auto elapsed = std::chrono::duration_cast<std::chrono::duration<double>>(
        end_time - start_time);
    state.SetIterationTime(elapsed.count());
  }
}

// Explicit iteration count bounds unique-string memory and cache growth while
// giving a uniform 200-sample run across platforms and repetitions.
constexpr int kUncachedIterations = 200;

#define MEDIA_CAN_PLAY_BENCHMARK(name, mime, key_system)             \
  BENCHMARK_CAPTURE(BM_MediaCanPlayMimeAndKeySystem_Cached, name,    \
                    (MediaCanPlayBenchmarkConfig{mime, key_system})) \
      ->UseRealTime()                                                \
      ->Unit(::benchmark::kMicrosecond);                             \
  BENCHMARK_CAPTURE(BM_MediaCanPlayMimeAndKeySystem_Uncached, name,  \
                    (MediaCanPlayBenchmarkConfig{mime, key_system})) \
      ->UseManualTime()                                              \
      ->Unit(::benchmark::kMicrosecond)                              \
      ->Iterations(kUncachedIterations);

MEDIA_CAN_PLAY_BENCHMARK_CONFIGS(MEDIA_CAN_PLAY_BENCHMARK)

#undef MEDIA_CAN_PLAY_BENCHMARK
#undef MEDIA_CAN_PLAY_BENCHMARK_CONFIGS

}  // namespace
}  // namespace starboard
