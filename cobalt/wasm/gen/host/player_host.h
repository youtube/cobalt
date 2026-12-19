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
// Players: the playback of the elementary streams of media.
//
// A player is named by a handle, which create() gives. The app makes a
// player for each playback, and destroys it afterwards. The callbacks of a
// player run on the instance's thread, after the import that caused them has
// returned.
//
// A player plays samples whose data is in a buffer store
// (buffer_store.widl). The app writes them ahead of time, with
// write_audio_samples() and write_video_samples(), and the player gives
// them to its decoders when they can take them: it does not ask the app for
// samples.
//
// An import does nothing if its `player` is not the handle of a player. If
// it has a result, the result is then false.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_PLAYER_HOST_H_
#define COBALT_WASM_GEN_HOST_PLAYER_HOST_H_

#include <stddef.h>
#include <stdint.h>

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

// The duration of media whose duration is not known, such as a live stream.
inline constexpr int64_t COBALT_PLAYER_NO_DURATION = -1;

// Whether a decoder can take more samples.
enum CobaltPlayerDecoderState : uint32_t {
  // The decoder asks for more samples.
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

// The state of the playback.
enum CobaltPlayerState : uint32_t {
  // The player has just been made. It expects a call of seek(), to start
  // prerolling.
  COBALT_PLAYER_STATE_INITIALIZED = 0,
  // The player collects enough data to fill its pipeline, before it starts
  // to present. After the first preroll there is always a video frame to
  // show, also when a seek makes the player preroll again.
  COBALT_PLAYER_STATE_PREROLLING = 1,
  // The player presents media: it plays, or it is paused. This state says
  // that the preroll has ended.
  COBALT_PLAYER_STATE_PRESENTING = 2,
  // The player presents media, and is paused at the end of the stream.
  COBALT_PLAYER_STATE_END_OF_STREAM = 3,
  // The player is destroyed. The app is not told: no callback of a player
  // runs after destroy().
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
  // The player can't decode the media. A player also says it when it can't
  // go on for another reason, which the message of the callback says: its
  // buffer store is destroyed, for example.
  COBALT_PLAYER_ERROR_DECODE = 0,
  // What the player can play has changed, likely because the system has
  // changed: an external GPU that decodes VP9 has been taken away, for
  // example. The app can try the playback again, maybe with another codec.
  // A player also says it when the app is concealed. From then on it plays
  // nothing, and an import does nothing with it, as with a handle that is
  // not one of a player. The app destroys it, and makes a new player when
  // the app is shown again.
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

// How the decoded video frames are output.
enum CobaltPlayerOutputMode : uint32_t {
  // The player makes a texture that the client draws each frame.
  COBALT_PLAYER_OUTPUT_MODE_DECODE_TO_TEXTURE = 0,
  // The platform shows the video on a layer far in the background, and puts
  // the graphics plane on top of it. The client punches a hole of alpha out
  // of the graphics plane, for the video to show through.
  COBALT_PLAYER_OUTPUT_MODE_PUNCH_OUT = 1,
  // Not an output mode.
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

// The state of a playback at one moment.
struct CobaltPlayerInfo {
  // The position of the playback, as exact as it can be, in microseconds.
  alignas(8) int64_t current_media_timestamp;
  // The duration of the media, as far as it is known, in microseconds.
  alignas(8) int64_t duration;
  // The start date of the media, in microseconds since 1601-01-01 UTC.
  alignas(8) int64_t start_date;
  // The size of the frame that is shown, in pixels. 0 if the player does not
  // give it.
  int32_t frame_width;
  int32_t frame_height;
  // Whether the playback is paused.
  bool is_paused;
  // The volume of the player, from 0 to 1.
  alignas(8) double volume;
  // The video frames that the player has got since it was made.
  int32_t total_video_frames;
  // The video frames that were decoded but not shown since then.
  int32_t dropped_video_frames;
  // The video frames that could not be decoded since then.
  int32_t corrupted_video_frames;
  // The rate of the playback: 1.0 is the normal speed.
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

// A setting of the platform that is tried out, for one player: an
// experimental feature. `key` is its name, such as
// "Media.EnableFlushDuringSeek": the names are those of the platform, and
// they come and go with its versions. `value` is 1 to turn on a feature that
// is on or off, and else the number of the feature.
struct CobaltPlayerExperimentalFeature {
  std::string_view key;
  int64_t value;
};

namespace guest {

// `CobaltPlayerExperimentalFeature` as it is in the guest's memory and in a
// payload.
struct CobaltPlayerExperimentalFeature {
  string_view key;
  alignas(8) int64_t value;
};
static_assert(sizeof(CobaltPlayerExperimentalFeature) == 16 &&
              alignof(CobaltPlayerExperimentalFeature) == 8);
static_assert(offsetof(CobaltPlayerExperimentalFeature, key) == 0);
static_assert(offsetof(CobaltPlayerExperimentalFeature, value) == 8);

}  // namespace guest

// Where the side data of a sample comes from.
enum CobaltPlayerSampleSideDataType : uint32_t {
  // The BlockAdditional data of a Matroska or WebM container. Its first 8
  // bytes are the BlockAddID, in big-endian order, and the content of the
  // BlockAdditional follows.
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

// Side data of a video sample: binary data that comes with it.
struct CobaltPlayerSampleSideData {
  CobaltPlayerSampleSideDataType side_data_type;
  base::span<const uint8_t> data;
};

namespace guest {

// `CobaltPlayerSampleSideData` as it is in the guest's memory and in a payload.
struct CobaltPlayerSampleSideData {
  CobaltPlayerSampleSideDataType side_data_type;
  span<const uint8_t> data;
};
static_assert(sizeof(CobaltPlayerSampleSideData) == 12 &&
              alignof(CobaltPlayerSampleSideData) == 4);
static_assert(offsetof(CobaltPlayerSampleSideData, side_data_type) == 0);
static_assert(offsetof(CobaltPlayerSampleSideData, data) == 4);

}  // namespace guest

// An audio sample: a whole audio frame.
struct CobaltPlayerAudioSample {
  // The buffer that has the data of the sample, in the buffer store of the
  // player.
  CobaltBufferStoreBufferId buffer;
  // The timestamp of the sample, in microseconds.
  int64_t timestamp;
  // How much of the sample is not played, at its start and at its end, in
  // microseconds.
  int64_t discarded_duration_from_front;
  int64_t discarded_duration_from_back;
  // What decrypts the sample: one element if the sample is encrypted, and
  // none if it is not.
  base::span<const CobaltDrmSampleInfo> drm_info;
};

namespace guest {

// `CobaltPlayerAudioSample` as it is in the guest's memory and in a payload.
struct CobaltPlayerAudioSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  alignas(8) int64_t discarded_duration_from_front;
  alignas(8) int64_t discarded_duration_from_back;
  span<const CobaltDrmSampleInfo> drm_info;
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

// A video sample: a sequence of whole NAL units.
struct CobaltPlayerVideoSample {
  // The buffer that has the data of the sample, in the buffer store of the
  // player.
  CobaltBufferStoreBufferId buffer;
  // The timestamp of the sample, in microseconds.
  int64_t timestamp;
  // Whether the sample is a key frame. An AVC key frame starts with the SPS
  // and PPS NAL units.
  bool is_key_frame;
  // The side data of the sample: one element if the sample has side data,
  // and none if it has not. The player copies it in write_video_samples().
  base::span<const CobaltPlayerSampleSideData> side_data;
  // What decrypts the sample: one element if the sample is encrypted, and
  // none if it is not.
  base::span<const CobaltDrmSampleInfo> drm_info;
};

namespace guest {

// `CobaltPlayerVideoSample` as it is in the guest's memory and in a payload.
struct CobaltPlayerVideoSample {
  CobaltBufferStoreBufferId buffer;
  alignas(8) int64_t timestamp;
  bool is_key_frame;
  span<const CobaltPlayerSampleSideData> side_data;
  span<const CobaltDrmSampleInfo> drm_info;
};
static_assert(sizeof(CobaltPlayerVideoSample) == 40 &&
              alignof(CobaltPlayerVideoSample) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, buffer) == 0);
static_assert(offsetof(CobaltPlayerVideoSample, timestamp) == 8);
static_assert(offsetof(CobaltPlayerVideoSample, is_key_frame) == 16);
static_assert(offsetof(CobaltPlayerVideoSample, side_data) == 20);
static_assert(offsetof(CobaltPlayerVideoSample, drm_info) == 28);

}  // namespace guest

// Not used right now: the player never runs it. The player takes samples
// ahead of time, and gives them to its decoders by itself when they ask.
// typedef void DecoderStatusCallback(Handle player, media::Type media_type,
//                                    DecoderState state);
using CobaltPlayerDecoderStatusCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltMediaType media_type,
                                 CobaltPlayerDecoderState state)>;

// Says that the state of the playback has changed. After a call of seek(),
// it says nothing more of the playback before that call, but for
// INITIALIZED, which the app is always told.
// typedef void StatusCallback(Handle player, State state);
using CobaltPlayerStatusCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltPlayerState state)>;

// Says that the player has an error. `message` says more about it, for a
// person to read: it can be empty. From the error on, the player plays
// nothing, and an import does nothing with it: the app destroys it.
// typedef void ErrorCallback(Handle player, Error error, string message);
using CobaltPlayerErrorCallback =
    base::RepeatingCallback<void(CobaltRuntimeHandle player,
                                 CobaltPlayerError error,
                                 std::string_view message)>;

// Imports: the host implements these.

// Makes a player, with everything that it needs to work. The result is 0 if
// a handle is not what it has to be, if the platform can't have one more
// player, or if it can't make this one.
//
// `buffer_store` is the buffer store that has the data of the samples that
// the player plays.
// `drm_system` is a DRM system of the interface drm if the stream has
// encrypted parts, and 0 if it has none.
//
// `video_surface_id` names the surface where the player shows its video. It
// is not a handle: the app picks the number, and gives the same one to the
// surface. The host pairs the player and the surface that have the same
// number, and the player then shows its video where the surface is. The app
// gives a number to one player and one surface at a time: the host does not
// check that. 0 is no surface. A player of media that has video needs a
// surface: the result is 0 if its `video_surface_id` is 0. A player of media
// that has no video can have 0.
//
// `audio_stream_info` and `video_stream_info` are those of the first samples.
// If the codec of one is NONE, the media has no such track: it has one track
// at least. The result is 0 also if the codec of one is not a codec of the
// enum. `output_mode` has to be PUNCH_OUT: no other mode is supported yet.
//
// `experimental_features` are the experimental features of the player. They
// are set when the player is made, and stay as they are for as long as it
// exists. A feature that is not given has its default, so an empty array
// gives a player with every default. The platform does nothing with a key
// that it does not know. If a key is given more than once, its last value
// counts. A platform without experimental features does nothing with them.
//
// The callbacks are those of the player for as long as it exists.
// MODULE_IMPORT Handle create(Handle buffer_store, Handle drm_system,
//                             uint32_t video_surface_id,
//                             media::AudioStreamInfo audio_stream_info,
//                             media::VideoStreamInfo video_stream_info,
//                             OutputMode output_mode,
//                             ARRAY(ExperimentalFeature) experimental_features,
//                             DecoderStatusCallback decoder_status_callback,
//                             StatusCallback status_callback,
//                             ErrorCallback error_callback);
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
    CobaltPlayerErrorCallback error_callback);

// Gives the output mode that the platform prefers for a playback.
// `drm_system`, `audio_stream_info` and `video_stream_info` are as those of
// create(). If `output_mode` is INVALID, the app has no wish. If not, the
// result is that mode if the platform supports it, and else as with INVALID.
// It does not say whether the media can be played. The result is INVALID if
// `drm_system` or a stream info is not what create() takes.
// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
CobaltPlayerOutputMode cobalt_player_get_preferred_output_mode(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle drm_system,
    const guest::CobaltMediaAudioStreamInfo& audio_stream_info,
    const guest::CobaltMediaVideoStreamInfo& video_stream_info,
    CobaltPlayerOutputMode output_mode);

// Destroys a player, with everything that it has. No callback of the player
// runs after it, and the handle is not one of a player any more.
// MODULE_IMPORT void destroy(Handle player);
void cobalt_player_destroy(const WasmEnvPtr& env, CobaltRuntimeHandle player);

// Tells the player to stop the playback, if it has started, to empty its
// decoders, and to go back to PREROLLING. The playback starts again when the
// player can show the frame at `seek_to_timestamp`, in microseconds, or the
// nearest that it can. The app calls it before it writes the first sample.
// The player lets go of the samples that were written and that it has not
// played: after the call, the app writes the samples of the new position.
// Their buffers are still in the buffer store, if the app has not removed
// them. A seek can come before an earlier one has ended. A timestamp below 0
// counts as 0.
// MODULE_IMPORT void seek(Handle player, int64_t seek_to_timestamp);
void cobalt_player_seek(const WasmEnvPtr& env,
                        CobaltRuntimeHandle player,
                        int64_t seek_to_timestamp);

// Tells the player that the audio samples that are written from now on are
// of the stream `stream_info`, as when the app goes to another bitrate or
// codec. media::can_change_type() says whether the platform allows the
// change: the app asks it before it changes the codec. The samples that
// were written before keep the stream info that the player had then. Nothing
// changes if the codec of `stream_info` is NONE or is not a codec of the
// enum, or if the player was made with no audio track.
// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
void cobalt_player_update_audio_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaAudioStreamInfo& stream_info);

// Tells the player the stream of the video samples that are written from now
// on, as update_audio_stream_info() does for audio.
// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
void cobalt_player_update_video_stream_info(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    const guest::CobaltMediaVideoStreamInfo& stream_info);

// Writes audio samples to the player. The player puts them after the audio
// samples that it has still to play, in the order of `samples`. Each sample
// is of the audio stream info that the player has now. The player plays a
// sample when its turn comes, so the app can write far ahead. The buffer of
// a sample stays in the store, and can be written again, with the same
// sample or with another one, as after a seek(). The player has an error,
// and its error callback runs with DECODE, if the buffer store is
// destroyed, if the `buffer` of a sample is not the id of a buffer of the
// store, if the `drm_info` of a sample has more than one element, or one
// that is not valid, if the player has no audio track, or if the end of the
// audio stream was written. The player plays nothing after an error.
// MODULE_IMPORT void write_audio_samples(Handle player,
//                                        ARRAY(AudioSample) samples);
void cobalt_player_write_audio_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerAudioSample> samples);

// Writes video samples to the player, as write_audio_samples() does for
// audio. The player also has an error if the `side_data` of a sample has
// more than one element, or one whose type is not of the enum.
// MODULE_IMPORT void write_video_samples(Handle player,
//                                        ARRAY(VideoSample) samples);
void cobalt_player_write_video_samples(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle player,
    base::span<const guest::CobaltPlayerVideoSample> samples);

// Tells the player that the stream of `media_type` has no more samples
// after those that were written: the player takes no more of them. A call
// of seek() undoes it, as it does the samples that were written.
// MODULE_IMPORT void write_end_of_stream(Handle player,
//                                        media::Type media_type);
void cobalt_player_write_end_of_stream(const WasmEnvPtr& env,
                                       CobaltRuntimeHandle player,
                                       CobaltMediaType media_type);

// Sets where the player shows its video, in the coordinates of the graphics
// plane: the upper left corner, and the size. It takes effect with the next
// frame of the graphics. Of two players that overlap, the one with the
// larger `z_index` is on top. Only a player with the output mode PUNCH_OUT
// uses it. It can be called for every frame of the graphics. It does nothing
// with a negative width or height, and nothing once the surface of the
// player has said where the video is: the surface places the player from
// then on.
// MODULE_IMPORT void set_bounds(Handle player, int32_t z_index, int32_t x,
//                               int32_t y, int32_t width, int32_t height);
void cobalt_player_set_bounds(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              int32_t z_index,
                              int32_t x,
                              int32_t y,
                              int32_t width,
                              int32_t height);

// Sets the rate of the playback: 1.0 is the normal speed, and 0.0 pauses.
// A rate below 0.0 counts as 0.0, and a rate above 16.0 as 16.0. The result
// is false if the player can't play at that rate.
// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
bool cobalt_player_set_playback_rate(const WasmEnvPtr& env,
                                     CobaltRuntimeHandle player,
                                     double playback_rate);

// Sets the volume of the player, from 0.0, which is silent, to 1.0. A
// volume below 0.0 counts as 0.0, and a volume above 1.0 as 1.0.
// MODULE_IMPORT void set_volume(Handle player, double volume);
void cobalt_player_set_volume(const WasmEnvPtr& env,
                              CobaltRuntimeHandle player,
                              double volume);

// Gives the state of the playback as it is now. It is cheap, and can be
// called often. The info is all zeros if the player has had an error.
// MODULE_IMPORT void get_info(Handle player, Info* info);
void cobalt_player_get_info(const WasmEnvPtr& env,
                            CobaltRuntimeHandle player,
                            CobaltPlayerInfo* info);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_PLAYER_HOST_H_
