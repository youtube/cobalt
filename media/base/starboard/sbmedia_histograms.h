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

#ifndef MEDIA_BASE_STARBOARD_SBMEDIA_HISTOGRAMS_H_
#define MEDIA_BASE_STARBOARD_SBMEDIA_HISTOGRAMS_H_

#include <algorithm>

// Names of the Cobalt.Media histograms recorded by Cobalt's Starboard media
// integration (SbPlayer, SbDrm, SbAudioSink, SbMedia, etc.). Must match
// tools/metrics/histograms/metadata/cobalt/histograms.xml.
namespace media {

// keep-sorted start by_regex=k\w+ newline_separated=yes skip_lines=1

// Maximum memory budget for audio decoder buffers in MiB.
inline constexpr char kAudioBufferBudgetHistogram[] =
    "Cobalt.Media.AudioBufferBudget";

// Allocation unit of the decoder buffer pool in MiB.
inline constexpr char kBufferAllocationUnitHistogram[] =
    "Cobalt.Media.BufferAllocationUnit";

// Color space of HDR video (more than 8 bits per channel) played by SbPlayer.
inline constexpr char kHdrMatrixHistogram[] = "Cobalt.Media.HDR.Matrix";

inline constexpr char kHdrPrimariesHistogram[] = "Cobalt.Media.HDR.Primaries";

inline constexpr char kHdrRangeHistogram[] = "Cobalt.Media.HDR.Range";

inline constexpr char kHdrTransferHistogram[] = "Cobalt.Media.HDR.Transfer";

// Initial capacity of the decoder buffer pool in MiB.
inline constexpr char kInitialBufferCapacityHistogram[] =
    "Cobalt.Media.InitialBufferCapacity";

// Whether the decoder buffer pool is allocated on demand.
inline constexpr char kIsBufferPoolAllocateOnDemandHistogram[] =
    "Cobalt.Media.IsBufferPoolAllocateOnDemand";

// Whether the DRM system supports updating its server certificate.
inline constexpr char kIsDrmServerCertificateUpdatableHistogram[] =
    "Cobalt.Media.IsDrmServerCertificateUpdatable";

// Latency of SbAudioSinkCreate(). The first call in the process is recorded
// separately from later ones.
inline constexpr char kSbAudioSinkCreateHistogram[] =
    "Cobalt.Media.LatencyTiming.SbAudioSinkCreate";

inline constexpr char kSbAudioSinkCreateSubsequentHistogram[] =
    "Cobalt.Media.LatencyTiming.SbAudioSinkCreate.Subsequent";

// Latency of SbAudioSinkDestroy().
inline constexpr char kSbAudioSinkDestroyHistogram[] =
    "Cobalt.Media.LatencyTiming.SbAudioSinkDestroy";

// Latency of SbAudioSinkGetMinBufferSizeInFrames().
inline constexpr char kSbAudioSinkGetMinBufferSizeInFramesHistogram[] =
    "Cobalt.Media.LatencyTiming.SbAudioSinkGetMinBufferSizeInFrames";

// Latency of SbDrmCloseSession().
inline constexpr char kSbDrmCloseSessionHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmCloseSession";

// Latency of SbDrmCreateSystem(), recorded for successful creates only. The
// first successful create in the process is recorded separately from later
// ones.
inline constexpr char kSbDrmCreateSystemHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmCreateSystem";

inline constexpr char kSbDrmCreateSystemSubsequentHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmCreateSystem.Subsequent";

// Latency of SbDrmGenerateSessionUpdateRequest().
inline constexpr char kSbDrmGenerateSessionUpdateRequestHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmGenerateSessionUpdateRequest";

// Latency of SbDrmGetMetrics().
inline constexpr char kSbDrmGetMetricsHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmGetMetrics";

// Latency of SbDrmUpdateServerCertificate().
inline constexpr char kSbDrmUpdateServerCertificateHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmUpdateServerCertificate";

// Time from the SbDrmUpdateServerCertificate() call until its callback runs,
// whether or not the update succeeded.
inline constexpr char kSbDrmUpdateServerCertificateToCallbackHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmUpdateServerCertificateToCallback";

// Latency of SbDrmUpdateSession().
inline constexpr char kSbDrmUpdateSessionHistogram[] =
    "Cobalt.Media.LatencyTiming.SbDrmUpdateSession";

// Latency of SbMediaCanPlayMimeAndKeySystem(). Subsampled at 10% to target ~1
// sample per video load/switch while keeping hot-path overhead negligible.
inline constexpr char kSbMediaCanPlayMimeAndKeySystemHistogram[] =
    "Cobalt.Media.LatencyTiming.SbMediaCanPlayMimeAndKeySystem";

// Latency of the Starboard call that creates the player: SbPlayerCreate(), or
// SbUrlPlayerCreate() for the tvOS URL player. Every call is recorded,
// including ones that fail to create a valid player. The first call in the
// process is recorded separately from later ones.
inline constexpr char kSbPlayerCreateHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerCreate";

inline constexpr char kSbPlayerCreateSubsequentHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerCreate.Subsequent";

// Time from the call that creates the player until the player first reports
// kSbPlayerStateInitialized. Split the same way as SbPlayerCreate.
inline constexpr char kSbPlayerCreateToInitializedHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerCreateToInitialized";

inline constexpr char kSbPlayerCreateToInitializedSubsequentHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerCreateToInitialized.Subsequent";

// Latency of SbPlayerDestroy(), split by the last state reported by the
// player.
inline constexpr char kSbPlayerDestroyBeforePrerollingHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerDestroy.BeforePrerolling";

inline constexpr char kSbPlayerDestroyEndOfStreamHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerDestroy.EndOfStream";

inline constexpr char kSbPlayerDestroyHistogramPrefix[] =
    "Cobalt.Media.LatencyTiming.SbPlayerDestroy";

inline constexpr char kSbPlayerDestroyPrerollingHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerDestroy.Prerolling";

inline constexpr char kSbPlayerDestroyPresentingHistogram[] =
    "Cobalt.Media.LatencyTiming.SbPlayerDestroy.Presenting";

// Color space of SDR video (8 bits per channel or fewer) played by SbPlayer.
inline constexpr char kSdrMatrixHistogram[] = "Cobalt.Media.SDR.Matrix";

inline constexpr char kSdrPrimariesHistogram[] = "Cobalt.Media.SDR.Primaries";

inline constexpr char kSdrRangeHistogram[] = "Cobalt.Media.SDR.Range";

inline constexpr char kSdrTransferHistogram[] = "Cobalt.Media.SDR.Transfer";

// Video decoder buffer budget in MiB returned by SbMediaGetVideoBufferBudget(),
// split by resolution tier.
inline constexpr char kVideoBufferBudget1080pHistogram[] =
    "Cobalt.Media.VideoBufferBudget.1080p";

inline constexpr char kVideoBufferBudget4kHdrHistogram[] =
    "Cobalt.Media.VideoBufferBudget.4kHdr";

inline constexpr char kVideoBufferBudget4kSdrHistogram[] =
    "Cobalt.Media.VideoBufferBudget.4kSdr";

inline constexpr char kVideoBufferBudgetAbove4kHistogram[] =
    "Cobalt.Media.VideoBufferBudget.Above4k";
// keep-sorted end

inline int BytesToHistogramMiB(int bytes) {
  constexpr int kBytesPerMiB = 1024 * 1024;
  return bytes > 0 ? std::max(1, bytes / kBytesPerMiB) : 0;
}

}  // namespace media

#endif  // MEDIA_BASE_STARBOARD_SBMEDIA_HISTOGRAMS_H_
