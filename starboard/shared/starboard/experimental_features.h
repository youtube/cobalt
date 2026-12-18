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

#ifndef STARBOARD_SHARED_STARBOARD_EXPERIMENTAL_FEATURES_H_
#define STARBOARD_SHARED_STARBOARD_EXPERIMENTAL_FEATURES_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include "starboard/extension/experimental/experimental_features.h"

namespace starboard {
namespace internal {

// Experiment framework uses 0 as the sentinel value for unset.
// e.g.,
// http://go/latestexpcl/player_web/features/player_web_cobalt.impl.gcl;l=332;rcl=862772714
constexpr int kH5vccUnsetSentinel = 0;

}  // namespace internal

// Strongly typed identifier for an experimental feature key used within
// Starboard.
//
// Threading & Lifetime: Lightweight constexpr wrappers around a compile-time
// string_view. Thread-safe and intended to be used as static constants.
template <typename T>
class ExperimentalFeatureKey {
 public:
  using ValueType = T;
  using DefaultValueType =
      std::conditional_t<std::is_same_v<T, std::string>, const char*, T>;

  template <size_t N>
  constexpr explicit ExperimentalFeatureKey(const char (&key)[N])
      : key_(key, N - 1), default_value_(std::nullopt) {}

  template <size_t N>
  constexpr explicit ExperimentalFeatureKey(const char (&key)[N],
                                            DefaultValueType default_value)
      : key_(key, N - 1), default_value_(default_value) {}

  constexpr std::string_view key() const { return key_; }
  constexpr const std::optional<DefaultValueType>& default_value() const {
    return default_value_;
  }

 private:
  std::string_view key_;
  std::optional<DefaultValueType> default_value_;
};

// Container for experimental feature settings stored per-thread in Starboard.
//
// Threading & Lifetime: Managed per thread via function-scoped thread-local
// storage. Instances are copyable and owned by the thread-local accessor.
class ExperimentalFeatures {
 public:
  using Value = std::variant<int64_t, std::string>;
  using Map = std::map<std::string, Value, std::less<>>;

  ExperimentalFeatures() = default;
  explicit ExperimentalFeatures(Map settings);
  ~ExperimentalFeatures() = default;

  // Returns the boolean value for the given key, falling back to false if the
  // key is missing or is unset with no default value.
  bool GetBool(const ExperimentalFeatureKey<bool>& key) const {
    return Get(key).value_or(false);
  }

  template <typename T>
  std::optional<T> Get(const ExperimentalFeatureKey<T>& key) const {
    auto it = settings_.find(key.key());
    if (it != settings_.end()) {
      if (auto val = GetValue<T>(it->second); val.has_value()) {
        return val;
      }
    }
    if (key.default_value().has_value()) {
      return T(*key.default_value());
    }
    return std::nullopt;
  }

  friend std::ostream& operator<<(std::ostream& os,
                                  const ExperimentalFeatures& features);

 private:
  template <typename T>
  std::optional<T> GetValue(const Value& val) const;

  Map settings_;
};

template <typename T>
inline std::optional<T> ExperimentalFeatures::GetValue(const Value& val) const {
  static_assert(!std::is_same_v<T, T>,
                "Unsupported type for ExperimentalFeatures::Get");
  return std::nullopt;
}

template <>
inline std::optional<bool> ExperimentalFeatures::GetValue<bool>(
    const Value& val) const {
  auto* int_val = std::get_if<int64_t>(&val);
  if (!int_val) {
    return std::nullopt;
  }
  return *int_val != 0;
}

template <>
inline std::optional<int> ExperimentalFeatures::GetValue<int>(
    const Value& val) const {
  auto* int_val = std::get_if<int64_t>(&val);
  if (!int_val || *int_val == internal::kH5vccUnsetSentinel) {
    return std::nullopt;
  }
  if (*int_val < std::numeric_limits<int>::min() ||
      *int_val > std::numeric_limits<int>::max()) {
    return std::nullopt;
  }
  return static_cast<int>(*int_val);
}

template <>
inline std::optional<std::string> ExperimentalFeatures::GetValue<std::string>(
    const Value& val) const {
  auto* str_val = std::get_if<std::string>(&val);
  if (!str_val) {
    return std::nullopt;
  }
  return *str_val;
}

// Sets the experimental features for the current thread.
void SetExperimentalFeaturesForCurrentThread(
    const StarboardExtensionExperimentalFeatures* experimental_features);

// Gets the experimental features for the current thread.
const ExperimentalFeatures& GetExperimentalFeaturesForCurrentThread();

// Get the extension API for configuring experimental features.
const void* GetExperimentalFeaturesConfigurationApi();

// Modes for Media.NdkAudioMode.
enum class NdkAudioMode {
  kDisabled = 0,  // Must stay 0: matches the experiment "unset" sentinel.
  kPullSink = 1,
  kAudioTrack = 2,
  kPullSinkPerformanceModeNone = 3,
};

inline const char* ToString(NdkAudioMode mode) {
  switch (mode) {
    case NdkAudioMode::kDisabled:
      return "disabled";
    case NdkAudioMode::kPullSink:
      return "pull_sink";
    case NdkAudioMode::kAudioTrack:
      return "audio_track";
    case NdkAudioMode::kPullSinkPerformanceModeNone:
      return "pull_sink_none";
  }
  return "unknown";
}

// -----------------------------------------------------------------------------
// Experimental Feature Key Constants
// -----------------------------------------------------------------------------
// Key constants for experimental features consumed directly within the
// Starboard platform implementation layer. For Chromium media layer settings,
// see media/base/starboard/experimental_features.h.
// keep-sorted start by_regex=k\w+ newline_separated=yes
inline constexpr ExperimentalFeatureKey<bool> kMediaAllowAudioWritingOnPause(
    "Media.AllowAudioWritingOnPause");

// Bitfield controlling Android video decoder improvements. Non-positive values
// (<= 0) are treated as disabled/placebo. Follow-up changes will expand the
// supported bits.
// TODO: b/588129850 - Remove this flag once the experiment is complete.
inline constexpr ExperimentalFeatureKey<int>
    kMediaAndroidVideoDecoderImprovements(
        "Media.AndroidVideoDecoderImprovements");

inline constexpr ExperimentalFeatureKey<bool>
    kMediaEnableAv1StartupOptimization("Media.EnableAv1StartupOptimization");

inline constexpr ExperimentalFeatureKey<bool>
    kMediaEnableCodecThreadImprovements("Media.EnableCodecThreadImprovements");

inline constexpr ExperimentalFeatureKey<bool> kMediaEnableFlushDuringSeek(
    "Media.EnableFlushDuringSeek");

inline constexpr ExperimentalFeatureKey<bool> kMediaEnableResetAudioDecoder(
    "Media.EnableResetAudioDecoder");

inline constexpr ExperimentalFeatureKey<bool> kMediaEnableTrivialOptimizations(
    "Media.EnableTrivialOptimizations");

inline constexpr ExperimentalFeatureKey<bool>
    kMediaEnableVideoRendererVspAdjustment(
        "Media.EnableVideoRendererVspAdjustment");

inline constexpr ExperimentalFeatureKey<bool> kMediaFlushAudioTrackDuringSeek(
    "Media.FlushAudioTrackDuringSeek");

inline constexpr ExperimentalFeatureKey<bool> kMediaForceDualThreads(
    "Media.ForceDualThreads");

// Decode-To-Texture (used by WebGL video shaders) may use this.
// Main tracking bug: b/490474392, DRM exploration: b/494037632
inline constexpr ExperimentalFeatureKey<bool> kMediaForceSoftwareVideoDecoder(
    "Media.ForceSoftwareVideoDecoder");

inline constexpr ExperimentalFeatureKey<bool>
    kMediaIgnoreStaleRenderedFramesAfterSeek(
        "Media.IgnoreStaleRenderedFramesAfterSeek");

// When enabled, MediaCodecVideoDecoder initializes `color_metadata_` from
// `StreamConfig` before creating the initial codec in its constructor so
// streams with non-identity color metadata (e.g., HDR or non-BT.709-limited
// SDR) do not create a default SDR codec and immediately tear it down on the
// first input buffer.
// TODO: b/588129850 - Remove this flag once the experiment is complete.
inline constexpr ExperimentalFeatureKey<bool>
    kMediaInitializeVideoCodecWithColorMetadata(
        "Media.InitializeVideoCodecWithColorMetadata");

// Selects which NDK audio mode to use. The int value maps to `NdkAudioMode`.
// TODO: b/565474970 - Remove this flag once the experiment is complete.
inline constexpr ExperimentalFeatureKey<int> kMediaNdkAudioMode(
    "Media.NdkAudioMode");

inline constexpr ExperimentalFeatureKey<bool> kMediaNdkVideo("Media.NdkVideo");

inline constexpr ExperimentalFeatureKey<bool> kMediaPauseUsingAudioTrackState(
    "Media.PauseUsingAudioTrackState");

// When set, AudioRendererPcm only resamples decoded audio when its sample rate
// has to change.  By default decoded audio that merely needs to be converted
// to float32 for the time stretcher is also routed through the resampler at
// a ratio of 1.0.
// TODO(b/511356295): Remove this flag once the experiment is complete.
inline constexpr ExperimentalFeatureKey<bool>
    kMediaSkipAudioResamplingOnUnchangedSampleRate(
        "Media.SkipAudioResamplingOnUnchangedSampleRate");

inline constexpr ExperimentalFeatureKey<bool> kMediaSkipFlushOnDecoderTeardown(
    "Media.SkipFlushOnDecoderTeardown");

inline constexpr ExperimentalFeatureKey<bool> kMediaSkipVideoFramesOver60Fps(
    "Media.SkipVideoFramesOver60Fps");

// When enabled, MediaCodecVideoDecoder anchors the 250 ms initial preroll
// deadline before creating the initial MediaCodec in its constructor, instead
// of starting the timeout when Seek() runs (so any time spent before the
// initial Seek(), including codec creation, counts toward the 250 ms budget).
// Subsequent seeks after Reset() use a fresh 250 ms deadline.
inline constexpr ExperimentalFeatureKey<bool>
    kMediaStartPrerollDeadlineAtCodecCreation(
        "Media.StartPrerollDeadlineAtCodecCreation");

// Number of times MediaCodecVideoDecoder re-attempts creating the platform
// MediaCodec after a creation failure, which can be transient on devices whose
// vendor HAL releases the previous codec instance asynchronously. While a retry
// is pending, inputs are buffered and the decoder keeps its output surface. A
// decode error is reported only once the retries are exhausted. The retry
// budget applies to each codec creation, and is refilled after a successful
// creation and on seek. Retries are disabled when unset, 0 or negative, in
// which case a creation failure is reported immediately.
inline constexpr ExperimentalFeatureKey<int> kMediaVideoCodecCreationRetryCount(
    "Media.VideoCodecCreationRetryCount");

// Base delay in milliseconds before a codec creation retry (see
// kMediaVideoCodecCreationRetryCount); attempt n waits n times this delay.
// Unset, 0 or negative retries without waiting. With N retries, playback may
// stall for up to N * (N + 1) / 2 times this delay before an error is
// reported, so keep both values small (e.g. a total wait well under a second).
inline constexpr ExperimentalFeatureKey<int>
    kMediaVideoCodecCreationRetryDelayMs(
        "Media.VideoCodecCreationRetryDelayMs");

inline constexpr ExperimentalFeatureKey<int>
    kMediaVideoDecoderInitialPrerollCount(
        "Media.VideoDecoderInitialPrerollCount");

inline constexpr ExperimentalFeatureKey<int>
    kMediaVideoRendererMinDecodedFrames("Media.VideoRendererMinDecodedFrames");

inline constexpr ExperimentalFeatureKey<int> kMediaVideoRendererMinInputBuffers(
    "Media.VideoRendererMinInputBuffers");

// Maximum time in milliseconds that a punch-out video decoder waits for the
// video surface to become available, e.g. while the app is brought back to the
// foreground and the surface is being recreated, or while a previous player is
// still releasing it. While waiting, inputs are buffered as for a codec
// creation retry, and the wait ends as soon as the surface is available. A
// decode error is reported only if the surface is still unavailable when the
// wait times out. Disabled when unset, 0 or negative, in which case a missing
// surface is reported immediately.
inline constexpr ExperimentalFeatureKey<int> kMediaVideoSurfaceWaitTimeoutMs(
    "Media.VideoSurfaceWaitTimeoutMs");
// keep-sorted end

}  // namespace starboard

#endif  // STARBOARD_SHARED_STARBOARD_EXPERIMENTAL_FEATURES_H_
