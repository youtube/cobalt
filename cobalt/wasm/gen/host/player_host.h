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

// Generated from player.widl. The host API of the interface `player`: its
// constants and types, and the functions that host code implements (imports)
// and calls (exports). Do not edit.
//
// Media elementary stream playback.
//
// Callbacks run on the instance's thread after the triggering import returns.
// Samples reference data stored in a buffer_store. The player pulls them: a
// decoder asks for data with DecoderStatusCallback, and the guest answers with
// one write.
//
// A `player` handle that names no player is a fault, except in destroy(),
// which then does nothing.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_PLAYER_HOST_H_
#define COBALT_WASM_GEN_HOST_PLAYER_HOST_H_

#include <stddef.h>
#include <stdint.h>

#include <optional>
#include <string_view>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "cobalt/wasm/gen/host/buffer_store_host.h"
#include "cobalt/wasm/gen/host/drm_host.h"
#include "cobalt/wasm/gen/host/media_host.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// Duration sentinel when total duration is unknown (e.g., live streams).
inline constexpr int64_t COBALT_PLAYER_NO_DURATION = -1;

// Decoder input readiness.
enum CobaltPlayerDecoderState : uint32_t {
  // Decoder is ready for more samples.
  COBALT_PLAYER_DECODER_STATE_NEEDS_DATA = 0,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerDecoderState value) {
  switch (value) {
    case COBALT_PLAYER_DECODER_STATE_NEEDS_DATA:
      return true;
  }
  return false;
}

// Playback lifecycle state.
enum CobaltPlayerState : uint32_t {
  // Newly created; awaiting seek() to start prerolling.
  COBALT_PLAYER_STATE_INITIALIZED = 0,
  // Buffering enough data to fill the pipeline before presenting. After the
  // initial preroll, a video frame remains displayed during subsequent seeks.
  COBALT_PLAYER_STATE_PREROLLING = 1,
  // Preroll complete; actively playing or paused.
  COBALT_PLAYER_STATE_PRESENTING = 2,
  // Reached the end of the stream and paused.
  COBALT_PLAYER_STATE_END_OF_STREAM = 3,
  // Destroyed (never reported; no callbacks run after destroy()).
  COBALT_PLAYER_STATE_DESTROYED = 4,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerState value) {
  switch (value) {
    case COBALT_PLAYER_STATE_INITIALIZED:
    case COBALT_PLAYER_STATE_PREROLLING:
    case COBALT_PLAYER_STATE_PRESENTING:
    case COBALT_PLAYER_STATE_END_OF_STREAM:
    case COBALT_PLAYER_STATE_DESTROYED:
      return true;
  }
  return false;
}

enum CobaltPlayerError : uint32_t {
  // Media decode failure or other fatal playback error described in the
  // callback message.
  COBALT_PLAYER_ERROR_DECODE = 0,
  // Playback capabilities changed (e.g., hardware decoder removed or app
  // concealed). The player stops and all subsequent imports become no-ops;
  // destroy it and create a new player when ready to retry.
  COBALT_PLAYER_ERROR_CAPABILITY_CHANGED = 1,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerError value) {
  switch (value) {
    case COBALT_PLAYER_ERROR_DECODE:
    case COBALT_PLAYER_ERROR_CAPABILITY_CHANGED:
      return true;
  }
  return false;
}

// Result of write_audio_samples(), write_video_samples() and
// write_end_of_stream(). Any value but WRITTEN means that nothing was written
// and that the player is unchanged: a report of the decoder stays unanswered.
enum CobaltPlayerWriteResult : uint32_t {
  // The player is in an error state (see ErrorCallback) and takes no writes.
  COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR = 0,
  // Written to the decoder.
  COBALT_PLAYER_WRITE_RESULT_WRITTEN = 1,
  // The decoder has not asked for data: wait for DecoderStatusCallback.
  COBALT_PLAYER_WRITE_RESULT_NOT_READY = 2,
  // No samples, or more than get_maximum_number_of_samples_per_write().
  COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE_COUNT = 3,
  // A sample is invalid: its buffer ID names no buffer of the store (or the
  // store was destroyed), or its `drm_info` or `side_data` is invalid.
  COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE = 4,
  // The player has no stream of that media type.
  COBALT_PLAYER_WRITE_RESULT_NO_STREAM = 5,
  // The end of the stream was already written: seek() resets it.
  COBALT_PLAYER_WRITE_RESULT_END_OF_STREAM_WRITTEN = 6,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerWriteResult value) {
  switch (value) {
    case COBALT_PLAYER_WRITE_RESULT_PLAYER_ERROR:
    case COBALT_PLAYER_WRITE_RESULT_WRITTEN:
    case COBALT_PLAYER_WRITE_RESULT_NOT_READY:
    case COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE_COUNT:
    case COBALT_PLAYER_WRITE_RESULT_INVALID_SAMPLE:
    case COBALT_PLAYER_WRITE_RESULT_NO_STREAM:
    case COBALT_PLAYER_WRITE_RESULT_END_OF_STREAM_WRITTEN:
      return true;
  }
  return false;
}

// How decoded video frames are composited.
enum CobaltPlayerOutputMode : uint32_t {
  // Player produces a texture that the client draws each frame.
  COBALT_PLAYER_OUTPUT_MODE_DECODE_TO_TEXTURE = 0,
  // Video renders on a background layer behind the graphics plane; the client
  // punches a transparent hole for it to show through.
  COBALT_PLAYER_OUTPUT_MODE_PUNCH_OUT = 1,
  // No/invalid output mode.
  COBALT_PLAYER_OUTPUT_MODE_INVALID = 2,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerOutputMode value) {
  switch (value) {
    case COBALT_PLAYER_OUTPUT_MODE_DECODE_TO_TEXTURE:
    case COBALT_PLAYER_OUTPUT_MODE_PUNCH_OUT:
    case COBALT_PLAYER_OUTPUT_MODE_INVALID:
      return true;
  }
  return false;
}

// Snapshot of current playback state.
struct CobaltPlayerInfo {
  // Current playback position in microseconds.
  alignas(8) int64_t current_media_timestamp;
  // Known media duration in microseconds (or NO_DURATION).
  alignas(8) int64_t duration;
  // Media start date in microseconds since 1601-01-01 UTC.
  alignas(8) int64_t start_date;
  // Displayed frame dimensions in pixels, or 0 if unavailable.
  int32_t frame_width;
  int32_t frame_height;
  // True if playback is paused.
  bool is_paused;
  // Current volume in [0.0, 1.0].
  alignas(8) double volume;
  // Total video frames received since player creation.
  int32_t total_video_frames;
  // Decoded video frames dropped before presentation.
  int32_t dropped_video_frames;
  // Video frames that failed to decode.
  int32_t corrupted_video_frames;
  // Current playback rate (1.0 = normal speed).
  alignas(8) double playback_rate;
};
static_assert(sizeof(CobaltPlayerInfo) == 72 && alignof(CobaltPlayerInfo) == 8);
static_assert(offsetof(CobaltPlayerInfo, current_media_timestamp) == 0);
static_assert(offsetof(CobaltPlayerInfo, duration) == 8);
static_assert(offsetof(CobaltPlayerInfo, start_date) == 16);
static_assert(offsetof(CobaltPlayerInfo, frame_width) == 24);
static_assert(offsetof(CobaltPlayerInfo, frame_height) == 28);
static_assert(offsetof(CobaltPlayerInfo, is_paused) == 32);
static_assert(offsetof(CobaltPlayerInfo, volume) == 40);
static_assert(offsetof(CobaltPlayerInfo, total_video_frames) == 48);
static_assert(offsetof(CobaltPlayerInfo, dropped_video_frames) == 52);
static_assert(offsetof(CobaltPlayerInfo, corrupted_video_frames) == 56);
static_assert(offsetof(CobaltPlayerInfo, playback_rate) == 64);

// Platform-defined per-player experimental setting (e.g.,
// "Media.EnableFlushDuringSeek"). Use `value = 1` to enable boolean features.
struct CobaltPlayerExperimentalFeature {
  std::string_view key;
  int64_t value;
};

namespace guest {

// `CobaltPlayerExperimentalFeature` as it is in the guest's memory and in a
// payload.
struct CobaltPlayerExperimentalFeature {
  guest::string_view key;
  alignas(8) int64_t value;
};
static_assert(sizeof(CobaltPlayerExperimentalFeature) == 16 &&
              alignof(CobaltPlayerExperimentalFeature) == 8);
static_assert(offsetof(CobaltPlayerExperimentalFeature, key) == 0);
static_assert(offsetof(CobaltPlayerExperimentalFeature, value) == 8);

}  // namespace guest

// Format of video sample side data.
enum CobaltPlayerSampleSideDataType : uint32_t {
  // Matroska/WebM BlockAdditional: 8-byte big-endian BlockAddID followed by
  // the BlockAdditional payload.
  COBALT_PLAYER_SAMPLE_SIDE_DATA_TYPE_MATROSKA_BLOCK_ADDITIONAL = 0,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltPlayerSampleSideDataType value) {
  switch (value) {
    case COBALT_PLAYER_SAMPLE_SIDE_DATA_TYPE_MATROSKA_BLOCK_ADDITIONAL:
      return true;
  }
  return false;
}

// Optional binary side data attached to a video sample.
struct CobaltPlayerSampleSideData {
  CobaltPlayerSampleSideDataType side_data_type;
  base::span<const uint8_t> data;
};

namespace guest {

// `CobaltPlayerSampleSideData` as it is in the guest's memory and in a payload.
struct CobaltPlayerSampleSideData {
  CobaltPlayerSampleSideDataType side_data_type;
  guest::span<const uint8_t> data;
};
static_assert(sizeof(CobaltPlayerSampleSideData) == 12 &&
              alignof(CobaltPlayerSampleSideData) == 4);
static_assert(offsetof(CobaltPlayerSampleSideData, side_data_type) == 0);
static_assert(offsetof(CobaltPlayerSampleSideData, data) == 4);

}  // namespace guest

// Single encoded audio frame.
struct CobaltPlayerAudioSample {
  // Buffer ID in the player's buffer store.
  CobaltBufferStoreBufferId buffer;
  // Presentation timestamp in microseconds.
  int64_t timestamp;
  // Microseconds to trim from the start and end of the sample.
  int64_t discarded_duration_from_front;
  int64_t discarded_duration_from_back;
  // Decryption metadata if encrypted.
  std::optional<CobaltDrmSampleInfo> drm_info;
};

namespace guest {

// `CobaltPlayerAudioSample` as it is in the guest's memory and in a payload.
struct CobaltPlayerAudioSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  alignas(8) int64_t discarded_duration_from_front;
  alignas(8) int64_t discarded_duration_from_back;
  guest::optional<const guest::CobaltDrmSampleInfo> drm_info;
};
static_assert(sizeof(CobaltPlayerAudioSample) == 40 &&
              alignof(CobaltPlayerAudioSample) == 8);
static_assert(offsetof(CobaltPlayerAudioSample, buffer) == 0);
static_assert(offsetof(CobaltPlayerAudioSample, timestamp) == 8);
static_assert(offsetof(CobaltPlayerAudioSample,
                       discarded_duration_from_front) == 16);
static_assert(offsetof(CobaltPlayerAudioSample, discarded_duration_from_back) ==
              24);
static_assert(offsetof(CobaltPlayerAudioSample, drm_info) == 32);

}  // namespace guest

// Video sample consisting of one or more complete NAL units.
struct CobaltPlayerVideoSample {
  // Buffer ID in the player's buffer store.
  CobaltBufferStoreBufferId buffer;
  // Presentation timestamp in microseconds.
  int64_t timestamp;
  // True for key frames (AVC key frames must begin with SPS and PPS NALUs).
  bool is_key_frame;
  // Optional side data, copied during write_video_samples().
  std::optional<CobaltPlayerSampleSideData> side_data;
  // Decryption metadata if encrypted.
  std::optional<CobaltDrmSampleInfo> drm_info;
};

namespace guest {

// `CobaltPlayerVideoSample` as it is in the guest's memory and in a payload.
struct CobaltPlayerVideoSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  bool is_key_frame;
  guest::optional<const guest::CobaltPlayerSampleSideData> side_data;
  guest::optional<const guest::CobaltDrmSampleInfo> drm_info;
};
static_assert(sizeof(CobaltPlayerVideoSample) == 32 &&
              alignof(CobaltPlayerVideoSample) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, buffer) == 0);
static_assert(offsetof(CobaltPlayerVideoSample, timestamp) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, is_key_frame) == 16);
static_assert(offsetof(CobaltPlayerVideoSample, side_data) == 20);
static_assert(offsetof(CobaltPlayerVideoSample, drm_info) == 24);

}  // namespace guest

// Reports that the decoder of `media_type` is ready for more input
// (NEEDS_DATA). The guest answers each report with one call for that
// `media_type`: write_audio_samples(), write_video_samples() or
// write_end_of_stream(). It may answer inside the callback or later, and the
// player reports again once it is ready for more. The first report follows the
// first seek(). A seek() cancels a report that is not yet answered: the guest
// then waits for the next one.
// typedef void DecoderStatusCallback(Handle player, media::Type media_type,
//                                    DecoderState state);
using CobaltPlayerDecoderStatusCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltMediaType media_type,
                                 CobaltPlayerDecoderState state)>;

// Reports playback state transitions. After seek(), stale transitions from
// before the seek are suppressed, except INITIALIZED which is always
// delivered.
// typedef void StatusCallback(Handle player, State state);
using CobaltPlayerStatusCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltPlayerState state)>;

// Reports a fatal player error with an optional human-readable `message`, at
// most once per player. Playback stops and subsequent imports are no-ops;
// destroy the player.
// typedef void ErrorCallback(Handle player, Error error, string message);
using CobaltPlayerErrorCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltPlayerError error,
                                 std::string_view message)>;

// Imports: the host implements these.

// Creates a player. Returns 0 if any handle is invalid, a codec is invalid or
// neither track is present, `output_mode` is unsupported, or the platform
// cannot allocate another player: `error_message` then says why.
//
// `buffer_store` holds sample data. `drm_system` is a drm handle for encrypted
// streams, or 0 for clear streams. The player uses `drm_system` until
// destroy(): destroy the player before the DRM system.
//
// `video_surface_id` is an app-chosen non-zero ID matching the target video
// surface (must be unique per active player/surface pair; not validated by the
// host). Required (non-zero) when video is present; may be 0 for audio-only.
//
// `audio_stream_info` and `video_stream_info` describe the initial tracks
// (codec NONE omits a track; at least one track is required). Only PUNCH_OUT
// is currently supported for `output_mode`.
//
// `experimental_features` apply for the player's lifetime. Omitted keys keep
// their defaults, unknown keys are ignored, and duplicate keys use the last
// value. Callbacks remain active until destroy().
//
// `error_message` receives the reason when create() returns 0 (see
// ErrorMessage). create() does not write it otherwise.
// MODULE_IMPORT Handle create(Handle buffer_store, Handle drm_system,
//                             uint32_t video_surface_id,
//                             media::AudioStreamInfo audio_stream_info,
//                             media::VideoStreamInfo video_stream_info,
//                             OutputMode output_mode,
//                             ARRAY(ExperimentalFeature) experimental_features,
//                             DecoderStatusCallback decoder_status_callback,
//                             StatusCallback status_callback,
//                             ErrorCallback error_callback,
//                             ErrorMessage* error_message);
CobaltRuntimeHandle cobalt_player_create(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    CobaltRuntimeHandle drm_system,
    uint32_t video_surface_id,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode,
    base::span<const guest::CobaltPlayerExperimentalFeature>
        experimental_features,
    CobaltPlayerDecoderStatusCallback decoder_status_callback,
    CobaltPlayerStatusCallback status_callback,
    CobaltPlayerErrorCallback error_callback,
    CobaltRuntimeErrorMessage* error_message);

// Returns the platform's preferred output mode for the given configuration
// (same argument rules as create()). If `output_mode` is not INVALID and is
// supported, returns it; otherwise returns the platform default. Returns
// INVALID if arguments are invalid. Does not check codec playability.
// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
CobaltPlayerOutputMode cobalt_player_get_preferred_output_mode(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode);

// Destroys `player`, invalidating its handle. No further callbacks will run.
// MODULE_IMPORT void destroy(Handle player);
void cobalt_player_destroy(const WasmEnvPtr& env, CobaltRuntimeHandle player);

// Stops playback, flushes decoders and the samples written to them, and
// transitions to PREROLLING targeting `seek_to_timestamp` (microseconds;
// negative values clamp to 0). Must be called before writing the first sample:
// the decoders ask for data after it. Buffered data remains in the buffer
// store. May be called while a previous seek is pending.
// MODULE_IMPORT void seek(Handle player, int64_t seek_to_timestamp);
void cobalt_player_seek(const WasmEnvPtr& env,
                        CobaltRuntimeHandle player,
                        int64_t seek_to_timestamp);

// Updates the stream configuration for subsequently written audio samples
// (e.g., bitrate or codec switch; check media::can_change_type() before
// changing codecs). Previously written samples keep their original info.
// No-op if the player has no audio track or `codec` is NONE/invalid.
// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
void cobalt_player_update_audio_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaAudioStreamInfo& stream_info);

// Updates the stream configuration for subsequently written video samples,
// with the same semantics as update_audio_stream_info().
// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
void cobalt_player_update_video_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaVideoStreamInfo& stream_info);

// Writes audio `samples` to the decoder, using the player's current audio
// stream info, in answer to a DecoderStatusCallback for audio. Takes 1 to
// get_maximum_number_of_samples_per_write() samples. Buffers may be reused
// across writes or seeks. Returns WRITTEN, or why nothing was written.
// MODULE_IMPORT WriteResult write_audio_samples(Handle player,
//                                               ARRAY(AudioSample) samples);
CobaltPlayerWriteResult cobalt_player_write_audio_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerAudioSample> samples);

// Writes video `samples`, with the same semantics as write_audio_samples().
// MODULE_IMPORT WriteResult write_video_samples(Handle player,
//                                               ARRAY(VideoSample) samples);
CobaltPlayerWriteResult cobalt_player_write_video_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerVideoSample> samples);

// Marks the end of the `media_type` stream, in answer to a
// DecoderStatusCallback for it; no more samples may be written for the stream
// until seek() resets it. Returns WRITTEN, or why nothing was written.
// MODULE_IMPORT WriteResult write_end_of_stream(Handle player,
//                                               media::Type media_type);
CobaltPlayerWriteResult cobalt_player_write_end_of_stream(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    CobaltMediaType media_type);

// Returns the most samples that one write_audio_samples() or
// write_video_samples() call may hold for `media_type`: at least 1, and fixed
// for the player's lifetime. Returns 0 if the player has no such track.
// MODULE_IMPORT uint32_t get_maximum_number_of_samples_per_write(
//     Handle player, media::Type media_type);
uint32_t cobalt_player_get_maximum_number_of_samples_per_write(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    CobaltMediaType media_type);

// Sets the video rectangle in graphics-plane coordinates for the next frame
// (PUNCH_OUT only; higher `z_index` renders on top). Safe to call every frame.
// No-op if `width` or `height` is negative, or once the paired surface takes
// over positioning.
// MODULE_IMPORT void set_bounds(Handle player, int32_t z_index, int32_t x,
//                               int32_t y, int32_t width, int32_t height);
void cobalt_player_set_bounds(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              int32_t z_index,
                              int32_t x,
                              int32_t y,
                              int32_t width,
                              int32_t height);

// Sets the playback speed (1.0 = normal, 0.0 = paused; clamped to
// [0.0, 16.0]). Returns false without changing the rate if unsupported or NaN.
// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
bool cobalt_player_set_playback_rate(const WasmEnvPtr& env,
                                     CobaltRuntimeHandle player,
                                     double playback_rate);

// Sets playback volume in [0.0, 1.0] (clamped; NaN is ignored).
// MODULE_IMPORT void set_volume(Handle player, double volume);
void cobalt_player_set_volume(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              double volume);

// Writes the current playback state into `info` (cheap; safe to poll often).
// Zero-fills `info` if the player is in an error state.
// MODULE_IMPORT void get_info(Handle player, Info* info);
void cobalt_player_get_info(const WasmEnvPtr& env,
                            CobaltRuntimeHandle player,
                            CobaltPlayerInfo* info);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_PLAYER_HOST_H_
