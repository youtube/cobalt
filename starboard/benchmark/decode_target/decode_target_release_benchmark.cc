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
#include <thread>

#include "starboard/benchmark/player/player_benchmark_helper.h"
#include "starboard/decode_target.h"
#include "starboard/player.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

constexpr char kAudioFile[] = "beneath_the_canopy_aac_stereo.dmp";
constexpr char kVideoFile[] = "beneath_the_canopy_137_avc.dmp";
constexpr auto kAcquireFramePollInterval = std::chrono::milliseconds(16);

bool InitializeAndPreroll(SbPlayerBenchmarkHelper* helper,
                          ::benchmark::State* state) {
  switch (helper->InitializePlayer(kAudioFile, kVideoFile,
                                   kSbPlayerOutputModeDecodeToTexture)) {
    case SbPlayerBenchmarkHelper::InitResult::kOk:
      break;
    case SbPlayerBenchmarkHelper::InitResult::kOutputModeNotSupported:
      state->SkipWithMessage(
          "Decode-to-texture output mode is not supported on this platform");
      return false;
    case SbPlayerBenchmarkHelper::InitResult::kFailed:
      state->SkipWithError("Player initialization failed");
      return false;
  }

  if (!helper->FeedUntilPresenting()) {
    helper->DestroyPlayer();
    state->SkipWithError("Player did not start presenting");
    return false;
  }

  return true;
}

template <typename Fn>
void RunOnGlesContextThread(SbPlayerBenchmarkHelper* helper, Fn fn) {
  SbDecodeTargetRunInGlesContext(
      helper->GetDecoderTargetProvider(),
      [](void* context) { (*static_cast<Fn*>(context))(); }, &fn);
}

SbDecodeTarget AcquireDecodeTarget(
    SbPlayerBenchmarkHelper* helper,
    SbPlayerBenchmarkHelper::Clock::duration timeout =
        SbPlayerBenchmarkHelper::kDefaultTimeout) {
  const auto deadline = SbPlayerBenchmarkHelper::Clock::now() + timeout;
  SbPlayer player = helper->GetPlayer();
  SbDecodeTarget target = kSbDecodeTargetInvalid;

  while (true) {
    RunOnGlesContextThread(helper, [player, &target]() {
      target = SbPlayerGetCurrentFrame(player);
    });
    if (SbDecodeTargetIsValid(target)) {
      return target;
    }
    if (SbPlayerBenchmarkHelper::Clock::now() >= deadline) {
      return kSbDecodeTargetInvalid;
    }
    std::this_thread::sleep_for(kAcquireFramePollInterval);
  }
}

std::chrono::duration<double> ReleaseOnGlesThread(
    SbPlayerBenchmarkHelper* helper,
    SbDecodeTarget target) {
  std::chrono::duration<double> elapsed{};
  RunOnGlesContextThread(helper, [target, &elapsed]() {
    const auto start = SbPlayerBenchmarkHelper::Clock::now();
    SbDecodeTargetRelease(target);
    const auto end = SbPlayerBenchmarkHelper::Clock::now();
    elapsed = end - start;
  });
  return elapsed;
}

void BM_DecodeTargetRelease(::benchmark::State& state) {
  SbPlayerBenchmarkHelper helper;

  for (auto _ : state) {
    if (!InitializeAndPreroll(&helper, &state)) {
      break;
    }

    SbDecodeTarget target = AcquireDecodeTarget(&helper);
    helper.DestroyPlayer();
    if (!SbDecodeTargetIsValid(target)) {
      state.SkipWithError("Timed out waiting for a valid SbDecodeTarget");
      break;
    }

    state.SetIterationTime(ReleaseOnGlesThread(&helper, target).count());
  }
}

[[maybe_unused]] const bool kRegistered = [] {
  ::benchmark::RegisterBenchmark("BM_DecodeTargetRelease",
                                 BM_DecodeTargetRelease)
      ->UseManualTime()
      ->Unit(::benchmark::kMicrosecond)
      ->Iterations(20);
  return true;
}();

}  // namespace
}  // namespace starboard
