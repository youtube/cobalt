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

#include "media/base/starboard/sbmedia_interface.h"

#include <atomic>

#include "base/check.h"
#include "base/metrics/histogram_functions.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "media/base/starboard/sbmedia_histograms.h"

namespace media {

namespace {

// Subsample subsequent SbMediaCanPlayMimeAndKeySystem() calls at 1% to avoid
// adding timing and histogram overhead on hot capability-probing paths (e.g.
// MediaSource.isTypeSupported() bursts).
constexpr double kCanPlayMimeAndKeySystemSubsampleProbability = 0.01;

std::atomic<bool> g_first_can_play_call_pending{true};
std::atomic<SbMediaInterface*> g_sbmedia_interface_for_testing{nullptr};

}  // namespace

// static
void DefaultSbMediaInterface::ResetFirstCanPlayCallForTesting() {
  g_first_can_play_call_pending.store(true, std::memory_order_relaxed);
}

SbMediaSupportType DefaultSbMediaInterface::CanPlayMimeAndKeySystem(
    const char* mime,
    const char* key_system) const {
  const bool is_first_call =
      g_first_can_play_call_pending.load(std::memory_order_relaxed) &&
      g_first_can_play_call_pending.exchange(false, std::memory_order_relaxed);
  const bool should_record =
      is_first_call || base::ShouldRecordSubsampledMetric(
                           kCanPlayMimeAndKeySystemSubsampleProbability);
  if (!should_record) {
    return SbMediaCanPlayMimeAndKeySystem(mime, key_system);
  }

  const base::ElapsedTimer timer;
  const SbMediaSupportType result =
      SbMediaCanPlayMimeAndKeySystem(mime, key_system);
  base::UmaHistogramCustomMicrosecondsTimes(
      is_first_call ? kSbMediaCanPlayMimeAndKeySystemHistogram
                    : kSbMediaCanPlayMimeAndKeySystemSubsequentHistogram,
      timer.Elapsed(),
      /*min=*/base::Microseconds(1), /*max=*/base::Seconds(10),
      /*buckets=*/50);
  return result;
}

bool DefaultSbMediaInterface::CanChangeType(const char* current_mime,
                                            const char* new_mime) const {
  return SbMediaCanChangeType(current_mime, new_mime);
}

int DefaultSbMediaInterface::GetAudioOutputCount() const {
  return SbMediaGetAudioOutputCount();
}

bool DefaultSbMediaInterface::GetAudioConfiguration(
    int output_index,
    SbMediaAudioConfiguration* out_configuration) const {
  DCHECK(out_configuration);
  if (!out_configuration) {
    return false;
  }
  return SbMediaGetAudioConfiguration(output_index, out_configuration);
}

int DefaultSbMediaInterface::GetBufferAllocationUnit() const {
  return SbMediaGetBufferAllocationUnit();
}

int DefaultSbMediaInterface::GetAudioBufferBudget() const {
  return SbMediaGetAudioBufferBudget();
}

int64_t DefaultSbMediaInterface::GetBufferGarbageCollectionDurationThreshold()
    const {
  return SbMediaGetBufferGarbageCollectionDurationThreshold();
}

int DefaultSbMediaInterface::GetInitialBufferCapacity() const {
  return SbMediaGetInitialBufferCapacity();
}

bool DefaultSbMediaInterface::IsBufferPoolAllocateOnDemand() const {
  return SbMediaIsBufferPoolAllocateOnDemand();
}

int DefaultSbMediaInterface::GetVideoBufferBudget(SbMediaVideoCodec codec,
                                                  int resolution_width,
                                                  int resolution_height,
                                                  int bits_per_pixel) const {
  return SbMediaGetVideoBufferBudget(codec, resolution_width, resolution_height,
                                     bits_per_pixel);
}

SbMediaInterface* GetSbMediaInterface() {
  SbMediaInterface* testing_interface =
      g_sbmedia_interface_for_testing.load(std::memory_order_acquire);
  if (testing_interface) {
    return testing_interface;
  }
  static base::NoDestructor<DefaultSbMediaInterface> default_interface;
  return default_interface.get();
}

void SetSbMediaInterfaceForTesting(SbMediaInterface* interface) {
  g_sbmedia_interface_for_testing.store(interface, std::memory_order_release);
}

}  // namespace media
