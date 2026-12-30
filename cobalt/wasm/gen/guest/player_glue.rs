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

//! Generated from player.widl. The glue of the interface `player`: the code
//! between the API (`player.rs`) and the raw ABI (`player_raw.rs`).
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use crate::media::{CobaltMediaAudioStreamInfo, CobaltMediaType, CobaltMediaVideoStreamInfo};
use crate::payload::Payload;
use crate::player::{
    CobaltPlayerAudioSample, CobaltPlayerDecoderState, CobaltPlayerDecoderStatusCallback,
    CobaltPlayerError, CobaltPlayerErrorCallback, CobaltPlayerExperimentalFeature,
    CobaltPlayerInfo, CobaltPlayerOutputMode, CobaltPlayerState, CobaltPlayerStatusCallback,
    CobaltPlayerVideoSample, CobaltPlayerWriteResult,
};
use crate::player_raw;
use crate::runtime::{CobaltRuntimeErrorMessage, CobaltRuntimeHandle};
use crate::runtime_glue;
use crate::wire::Str;

// ---- Callback types ----

// typedef void DecoderStatusCallback(Handle player, media::Type media_type,
//                                    DecoderState state);
pub(crate) fn new_cobalt_player_decoder_status_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, CobaltMediaType, CobaltPlayerDecoderState) + 'static,
) -> CobaltPlayerDecoderStatusCallback {
    let run_ = move |(player, media_type, state): (u32, u32, u32)| {
        f_(player, CobaltMediaType(media_type), CobaltPlayerDecoderState(state))
    };
    CobaltPlayerDecoderStatusCallback { id: runtime_glue::CALLBACKS_VIII.register(run_) }
}

impl Drop for CobaltPlayerDecoderStatusCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VIII.unregister(self.id);
    }
}

// typedef void StatusCallback(Handle player, State state);
pub(crate) fn new_cobalt_player_status_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, CobaltPlayerState) + 'static,
) -> CobaltPlayerStatusCallback {
    let run_ = move |(player, state): (u32, u32)| f_(player, CobaltPlayerState(state));
    CobaltPlayerStatusCallback { id: runtime_glue::CALLBACKS_VII.register(run_) }
}

impl Drop for CobaltPlayerStatusCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VII.unregister(self.id);
    }
}

// typedef void ErrorCallback(Handle player, Error error, string message);
pub(crate) fn new_cobalt_player_error_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, CobaltPlayerError, &str) + 'static,
) -> CobaltPlayerErrorCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            player: CobaltRuntimeHandle,
            error: CobaltPlayerError,
            message: Str<'a>,
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 16 && align_of::<Header_<'_>>() == 4);
        // SAFETY: no other payload is alive. A call from the host takes its
        // payload once, and such calls do not nest (R7.15).
        let payload_ = unsafe { Payload::take(payload_size) };
        // SAFETY: `Header_` is the header of this callback type (R13.11).
        let header_ = unsafe { payload_.header::<Header_<'_>>() };
        f_(header_.player, header_.error, header_.message.as_str())
    };
    CobaltPlayerErrorCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}

impl Drop for CobaltPlayerErrorCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VI.unregister(self.id);
    }
}

// ---- Imports ----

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
#[inline]
pub(crate) fn cobalt_player_create(
    buffer_store: CobaltRuntimeHandle,
    drm_system: CobaltRuntimeHandle,
    video_surface_id: u32,
    audio_stream_info: &CobaltMediaAudioStreamInfo<'_>,
    video_stream_info: &CobaltMediaVideoStreamInfo<'_>,
    output_mode: CobaltPlayerOutputMode,
    experimental_features: &[CobaltPlayerExperimentalFeature<'_>],
    decoder_status_callback: &CobaltPlayerDecoderStatusCallback,
    status_callback: &CobaltPlayerStatusCallback,
    error_callback: &CobaltPlayerErrorCallback,
    error_message: &mut CobaltRuntimeErrorMessage,
) -> CobaltRuntimeHandle {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5, R12.6).
    unsafe {
        player_raw::cobalt_player_create(
            buffer_store,
            drm_system,
            video_surface_id,
            audio_stream_info as *const CobaltMediaAudioStreamInfo<'_> as u32,
            video_stream_info as *const CobaltMediaVideoStreamInfo<'_> as u32,
            output_mode.0,
            experimental_features.as_ptr() as u32,
            experimental_features.len() as u32,
            decoder_status_callback.id,
            status_callback.id,
            error_callback.id,
            error_message as *mut CobaltRuntimeErrorMessage as u32,
        )
    }
}

// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
#[inline]
pub(crate) fn cobalt_player_get_preferred_output_mode(
    drm_system: CobaltRuntimeHandle,
    audio_stream_info: &CobaltMediaAudioStreamInfo<'_>,
    video_stream_info: &CobaltMediaVideoStreamInfo<'_>,
    output_mode: CobaltPlayerOutputMode,
) -> CobaltPlayerOutputMode {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        player_raw::cobalt_player_get_preferred_output_mode(
            drm_system,
            audio_stream_info as *const CobaltMediaAudioStreamInfo<'_> as u32,
            video_stream_info as *const CobaltMediaVideoStreamInfo<'_> as u32,
            output_mode.0,
        )
    };
    CobaltPlayerOutputMode(result_)
}

// MODULE_IMPORT void destroy(Handle player);
#[inline]
pub(crate) fn cobalt_player_destroy(player: CobaltRuntimeHandle) {
    unsafe { player_raw::cobalt_player_destroy(player) }
}

// MODULE_IMPORT void seek(Handle player, int64_t seek_to_timestamp);
#[inline]
pub(crate) fn cobalt_player_seek(player: CobaltRuntimeHandle, seek_to_timestamp: i64) {
    unsafe { player_raw::cobalt_player_seek(player, seek_to_timestamp as u64) }
}

// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
#[inline]
pub(crate) fn cobalt_player_update_audio_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaAudioStreamInfo<'_>,
) {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        player_raw::cobalt_player_update_audio_stream_info(
            player,
            stream_info as *const CobaltMediaAudioStreamInfo<'_> as u32,
        )
    }
}

// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
#[inline]
pub(crate) fn cobalt_player_update_video_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaVideoStreamInfo<'_>,
) {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    unsafe {
        player_raw::cobalt_player_update_video_stream_info(
            player,
            stream_info as *const CobaltMediaVideoStreamInfo<'_> as u32,
        )
    }
}

// MODULE_IMPORT WriteResult write_audio_samples(Handle player,
//                                               ARRAY(AudioSample) samples);
#[inline]
pub(crate) fn cobalt_player_write_audio_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerAudioSample<'_>],
) -> CobaltPlayerWriteResult {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        player_raw::cobalt_player_write_audio_samples(
            player,
            samples.as_ptr() as u32,
            samples.len() as u32,
        )
    };
    CobaltPlayerWriteResult(result_)
}

// MODULE_IMPORT WriteResult write_video_samples(Handle player,
//                                               ARRAY(VideoSample) samples);
#[inline]
pub(crate) fn cobalt_player_write_video_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerVideoSample<'_>],
) -> CobaltPlayerWriteResult {
    // SAFETY: the addresses are valid for the call (R12.4, R12.5).
    let result_ = unsafe {
        player_raw::cobalt_player_write_video_samples(
            player,
            samples.as_ptr() as u32,
            samples.len() as u32,
        )
    };
    CobaltPlayerWriteResult(result_)
}

// MODULE_IMPORT WriteResult write_end_of_stream(Handle player,
//                                               media::Type media_type);
#[inline]
pub(crate) fn cobalt_player_write_end_of_stream(
    player: CobaltRuntimeHandle,
    media_type: CobaltMediaType,
) -> CobaltPlayerWriteResult {
    let result_ = unsafe { player_raw::cobalt_player_write_end_of_stream(player, media_type.0) };
    CobaltPlayerWriteResult(result_)
}

// MODULE_IMPORT uint32_t get_maximum_number_of_samples_per_write(
//     Handle player, media::Type media_type);
#[inline]
pub(crate) fn cobalt_player_get_maximum_number_of_samples_per_write(
    player: CobaltRuntimeHandle,
    media_type: CobaltMediaType,
) -> u32 {
    unsafe {
        player_raw::cobalt_player_get_maximum_number_of_samples_per_write(player, media_type.0)
    }
}

// MODULE_IMPORT void set_bounds(Handle player, int32_t z_index, int32_t x,
//                               int32_t y, int32_t width, int32_t height);
#[inline]
pub(crate) fn cobalt_player_set_bounds(
    player: CobaltRuntimeHandle,
    z_index: i32,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
) {
    unsafe {
        player_raw::cobalt_player_set_bounds(
            player,
            z_index as u32,
            x as u32,
            y as u32,
            width as u32,
            height as u32,
        )
    }
}

// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
#[inline]
pub(crate) fn cobalt_player_set_playback_rate(
    player: CobaltRuntimeHandle,
    playback_rate: f64,
) -> bool {
    let result_ = unsafe { player_raw::cobalt_player_set_playback_rate(player, playback_rate) };
    result_ != 0
}

// MODULE_IMPORT void set_volume(Handle player, double volume);
#[inline]
pub(crate) fn cobalt_player_set_volume(player: CobaltRuntimeHandle, volume: f64) {
    unsafe { player_raw::cobalt_player_set_volume(player, volume) }
}

// MODULE_IMPORT void get_info(Handle player, Info* info);
#[inline]
pub(crate) fn cobalt_player_get_info(player: CobaltRuntimeHandle, info: &mut CobaltPlayerInfo) {
    // SAFETY: the addresses are valid for the call (R12.5, R12.6).
    unsafe { player_raw::cobalt_player_get_info(player, info as *mut CobaltPlayerInfo as u32) }
}
