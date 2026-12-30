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

// Generated from player.widl. The glue of the interface `player`: the code
// between the raw functions (`player_raw.h`) and the functions of host code
// (`player_host.h`). Do not edit.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#include <stddef.h>

#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/player_host.h"
#include "cobalt/wasm/gen/host/player_raw.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/payload.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

// typedef void DecoderStatusCallback(Handle player, media::Type media_type,
//                                    DecoderState state);
void RunCobaltPlayerDecoderStatusCallback(const WasmEnvPtr& env_,
                                          uint32_t id_,
                                          CobaltRuntimeHandle player,
                                          CobaltMediaType media_type,
                                          CobaltPlayerDecoderState state) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_viii(*instance_, id_, player,
                               static_cast<uint32_t>(media_type),
                               static_cast<uint32_t>(state));
  DCHECK(!env_ || instance_->EndExport());
}

// typedef void StatusCallback(Handle player, State state);
void RunCobaltPlayerStatusCallback(const WasmEnvPtr& env_,
                                   uint32_t id_,
                                   CobaltRuntimeHandle player,
                                   CobaltPlayerState state) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_vii(*instance_, id_, player,
                              static_cast<uint32_t>(state));
  DCHECK(!env_ || instance_->EndExport());
}

// The parameters of RunCobaltPlayerErrorCallback(), as host code passes them.
struct CobaltPlayerErrorCallbackParams_ {
  CobaltRuntimeHandle player;
  CobaltPlayerError error;
  std::string_view message;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltPlayerErrorCallbackHeader_ {
  CobaltRuntimeHandle player;
  CobaltPlayerError error;
  guest::string_view message;
};
static_assert(sizeof(CobaltPlayerErrorCallbackHeader_) == 16 &&
              alignof(CobaltPlayerErrorCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const CobaltPlayerErrorCallbackParams_& value) {
  size_t size_ = PayloadAlign(sizeof(CobaltPlayerErrorCallbackHeader_));
  size_ += PayloadAlign(value.message.size());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const CobaltPlayerErrorCallbackParams_& value) {
  CobaltPlayerErrorCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.player = value.player;
  header_.error = value.error;
  header_.message = {writer.AppendString(value.message),
                     static_cast<uint32_t>(value.message.size())};
  writer.Write(header_address_, header_);
}

// typedef void ErrorCallback(Handle player, Error error, string message);
void RunCobaltPlayerErrorCallback(const WasmEnvPtr& env_,
                                  uint32_t id_,
                                  CobaltRuntimeHandle player,
                                  CobaltPlayerError error,
                                  std::string_view message) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  const CobaltPlayerErrorCallbackParams_ params_{player, error, message};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_, base::BindOnce(
                 [](const CobaltPlayerErrorCallbackParams_* value_,
                    PayloadWriter& writer_) { WriteParams(writer_, *value_); },
                 base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}

}  // namespace

namespace raw {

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
uint32_t cobalt_player_create(WasmEnv& env,
                              uint32_t buffer_store,
                              uint32_t drm_system,
                              uint32_t video_surface_id,
                              uint32_t audio_stream_info,
                              uint32_t video_stream_info,
                              uint32_t output_mode,
                              uint32_t experimental_features,
                              uint32_t experimental_features_count,
                              uint32_t decoder_status_callback,
                              uint32_t status_callback,
                              uint32_t error_callback,
                              uint32_t error_message) {
  DCHECK(env.BeginImport());
  const guest::CobaltMediaAudioStreamInfo* audio_stream_info_ =
      env.GuestValue<const guest::CobaltMediaAudioStreamInfo>(
          audio_stream_info);
  const guest::CobaltMediaVideoStreamInfo* video_stream_info_ =
      env.GuestValue<const guest::CobaltMediaVideoStreamInfo>(
          video_stream_info);
  const auto output_mode_ = static_cast<CobaltPlayerOutputMode>(output_mode);
  DCHECK(IsValid(output_mode_));
  const base::span<const guest::CobaltPlayerExperimentalFeature>
      experimental_features_ =
          env.GuestArray<const guest::CobaltPlayerExperimentalFeature>(
              experimental_features, experimental_features_count);
  CobaltRuntimeErrorMessage* error_message_ =
      env.GuestValue<CobaltRuntimeErrorMessage>(error_message);
  if (env.is_dead()) {
    return 0;
  }
  const CobaltRuntimeHandle result_ = cobalt::wasm::cobalt_player_create(
      env.GetWeakPtr(), buffer_store, drm_system, video_surface_id,
      *audio_stream_info_, *video_stream_info_, output_mode_,
      experimental_features_,
      base::BindRepeating(&RunCobaltPlayerDecoderStatusCallback,
                          env.GetWeakPtr(), decoder_status_callback),
      base::BindRepeating(&RunCobaltPlayerStatusCallback, env.GetWeakPtr(),
                          status_callback),
      base::BindRepeating(&RunCobaltPlayerErrorCallback, env.GetWeakPtr(),
                          error_callback),
      error_message_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
uint32_t cobalt_player_get_preferred_output_mode(WasmEnv& env,
                                                 uint32_t drm_system,
                                                 uint32_t audio_stream_info,
                                                 uint32_t video_stream_info,
                                                 uint32_t output_mode) {
  DCHECK(env.BeginImport());
  const guest::CobaltMediaAudioStreamInfo* audio_stream_info_ =
      env.GuestValue<const guest::CobaltMediaAudioStreamInfo>(
          audio_stream_info);
  const guest::CobaltMediaVideoStreamInfo* video_stream_info_ =
      env.GuestValue<const guest::CobaltMediaVideoStreamInfo>(
          video_stream_info);
  const auto output_mode_ = static_cast<CobaltPlayerOutputMode>(output_mode);
  DCHECK(IsValid(output_mode_));
  if (env.is_dead()) {
    return 0;
  }
  const CobaltPlayerOutputMode result_ =
      cobalt::wasm::cobalt_player_get_preferred_output_mode(
          env.GetWeakPtr(), drm_system, *audio_stream_info_,
          *video_stream_info_, output_mode_);
  DCHECK(env.EndImport());
  return static_cast<uint32_t>(result_);
}

// MODULE_IMPORT void destroy(Handle player);
void cobalt_player_destroy(WasmEnv& env, uint32_t player) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_player_destroy(env.GetWeakPtr(), player);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void seek(Handle player, int64_t seek_to_timestamp);
void cobalt_player_seek(WasmEnv& env,
                        uint32_t player,
                        uint64_t seek_to_timestamp) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_player_seek(env.GetWeakPtr(), player, seek_to_timestamp);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
void cobalt_player_update_audio_stream_info(WasmEnv& env,
                                            uint32_t player,
                                            uint32_t stream_info) {
  DCHECK(env.BeginImport());
  const guest::CobaltMediaAudioStreamInfo* stream_info_ =
      env.GuestValue<const guest::CobaltMediaAudioStreamInfo>(stream_info);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_player_update_audio_stream_info(env.GetWeakPtr(), player,
                                                       *stream_info_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
void cobalt_player_update_video_stream_info(WasmEnv& env,
                                            uint32_t player,
                                            uint32_t stream_info) {
  DCHECK(env.BeginImport());
  const guest::CobaltMediaVideoStreamInfo* stream_info_ =
      env.GuestValue<const guest::CobaltMediaVideoStreamInfo>(stream_info);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_player_update_video_stream_info(env.GetWeakPtr(), player,
                                                       *stream_info_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT WriteResult write_audio_samples(Handle player,
//                                               ARRAY(AudioSample) samples);
uint32_t cobalt_player_write_audio_samples(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t samples,
                                           uint32_t samples_count) {
  DCHECK(env.BeginImport());
  const base::span<const guest::CobaltPlayerAudioSample> samples_ =
      env.GuestArray<const guest::CobaltPlayerAudioSample>(samples,
                                                           samples_count);
  if (env.is_dead()) {
    return 0;
  }
  const CobaltPlayerWriteResult result_ =
      cobalt::wasm::cobalt_player_write_audio_samples(env.GetWeakPtr(), player,
                                                      samples_);
  DCHECK(env.EndImport());
  return static_cast<uint32_t>(result_);
}

// MODULE_IMPORT WriteResult write_video_samples(Handle player,
//                                               ARRAY(VideoSample) samples);
uint32_t cobalt_player_write_video_samples(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t samples,
                                           uint32_t samples_count) {
  DCHECK(env.BeginImport());
  const base::span<const guest::CobaltPlayerVideoSample> samples_ =
      env.GuestArray<const guest::CobaltPlayerVideoSample>(samples,
                                                           samples_count);
  if (env.is_dead()) {
    return 0;
  }
  const CobaltPlayerWriteResult result_ =
      cobalt::wasm::cobalt_player_write_video_samples(env.GetWeakPtr(), player,
                                                      samples_);
  DCHECK(env.EndImport());
  return static_cast<uint32_t>(result_);
}

// MODULE_IMPORT WriteResult write_end_of_stream(Handle player,
//                                               media::Type media_type);
uint32_t cobalt_player_write_end_of_stream(WasmEnv& env,
                                           uint32_t player,
                                           uint32_t media_type) {
  DCHECK(env.BeginImport());
  const auto media_type_ = static_cast<CobaltMediaType>(media_type);
  DCHECK(IsValid(media_type_));
  const CobaltPlayerWriteResult result_ =
      cobalt::wasm::cobalt_player_write_end_of_stream(env.GetWeakPtr(), player,
                                                      media_type_);
  DCHECK(env.EndImport());
  return static_cast<uint32_t>(result_);
}

// MODULE_IMPORT uint32_t get_maximum_number_of_samples_per_write(
//     Handle player, media::Type media_type);
uint32_t cobalt_player_get_maximum_number_of_samples_per_write(
    WasmEnv& env,
    uint32_t player,
    uint32_t media_type) {
  DCHECK(env.BeginImport());
  const auto media_type_ = static_cast<CobaltMediaType>(media_type);
  DCHECK(IsValid(media_type_));
  const uint32_t result_ =
      cobalt::wasm::cobalt_player_get_maximum_number_of_samples_per_write(
          env.GetWeakPtr(), player, media_type_);
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void set_bounds(Handle player, int32_t z_index, int32_t x,
//                               int32_t y, int32_t width, int32_t height);
void cobalt_player_set_bounds(WasmEnv& env,
                              uint32_t player,
                              uint32_t z_index,
                              uint32_t x,
                              uint32_t y,
                              uint32_t width,
                              uint32_t height) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_player_set_bounds(env.GetWeakPtr(), player, z_index, x,
                                         y, width, height);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
uint32_t cobalt_player_set_playback_rate(WasmEnv& env,
                                         uint32_t player,
                                         double playback_rate) {
  DCHECK(env.BeginImport());
  const bool result_ = cobalt::wasm::cobalt_player_set_playback_rate(
      env.GetWeakPtr(), player, playback_rate);
  DCHECK(env.EndImport());
  return result_ ? 1 : 0;
}

// MODULE_IMPORT void set_volume(Handle player, double volume);
void cobalt_player_set_volume(WasmEnv& env, uint32_t player, double volume) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_player_set_volume(env.GetWeakPtr(), player, volume);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void get_info(Handle player, Info* info);
void cobalt_player_get_info(WasmEnv& env, uint32_t player, uint32_t info) {
  DCHECK(env.BeginImport());
  CobaltPlayerInfo* info_ = env.GuestValue<CobaltPlayerInfo>(info);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_player_get_info(env.GetWeakPtr(), player, info_);
  DCHECK(env.EndImport());
}

}  // namespace raw

}  // namespace cobalt::wasm
