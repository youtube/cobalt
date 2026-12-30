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

//! Generated from player.widl. The API of the interface `player`, for app
//! code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// Media elementary stream playback.
//
// Callbacks run on the instance's thread after the triggering import returns.
// Samples reference data stored in a buffer_store. The player pulls them: a
// decoder asks for data with DecoderStatusCallback, and the guest answers with
// one write.
//
// A `player` handle that names no player is a fault, except in destroy(),
// which then does nothing.

use crate::buffer_store::CobaltBufferStoreBufferId;
use crate::drm::CobaltDrmSampleInfo;
use crate::media::{CobaltMediaAudioStreamInfo, CobaltMediaType, CobaltMediaVideoStreamInfo};
use crate::player_glue;
use crate::runtime::{CobaltRuntimeErrorMessage, CobaltRuntimeHandle};
use crate::wire::{Slice, Str};

// Duration sentinel when total duration is unknown (e.g., live streams).
pub const COBALT_PLAYER_NO_DURATION: i64 = -1;

// Decoder input readiness.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerDecoderState(pub(crate) u32);

impl CobaltPlayerDecoderState {
    // Decoder is ready for more samples.
    pub const NEEDS_DATA: Self = Self(0);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Playback lifecycle state.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerState(pub(crate) u32);

impl CobaltPlayerState {
    // Newly created; awaiting seek() to start prerolling.
    pub const INITIALIZED: Self = Self(0);
    // Buffering enough data to fill the pipeline before presenting. After the
    // initial preroll, a video frame remains displayed during subsequent seeks.
    pub const PREROLLING: Self = Self(1);
    // Preroll complete; actively playing or paused.
    pub const PRESENTING: Self = Self(2);
    // Reached the end of the stream and paused.
    pub const END_OF_STREAM: Self = Self(3);
    // Destroyed (never reported; no callbacks run after destroy()).
    pub const DESTROYED: Self = Self(4);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerError(pub(crate) u32);

impl CobaltPlayerError {
    // Media decode failure or other fatal playback error described in the
    // callback message.
    pub const DECODE: Self = Self(0);
    // Playback capabilities changed (e.g., hardware decoder removed or app
    // concealed). The player stops and all subsequent imports become no-ops;
    // destroy it and create a new player when ready to retry.
    pub const CAPABILITY_CHANGED: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Result of write_audio_samples(), write_video_samples() and
// write_end_of_stream(). Any value but WRITTEN means that nothing was written
// and that the player is unchanged: a report of the decoder stays unanswered.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerWriteResult(pub(crate) u32);

impl CobaltPlayerWriteResult {
    // The player is in an error state (see ErrorCallback) and takes no writes.
    pub const PLAYER_ERROR: Self = Self(0);
    // Written to the decoder.
    pub const WRITTEN: Self = Self(1);
    // The decoder has not asked for data: wait for DecoderStatusCallback.
    pub const NOT_READY: Self = Self(2);
    // No samples, or more than get_maximum_number_of_samples_per_write().
    pub const INVALID_SAMPLE_COUNT: Self = Self(3);
    // A sample is invalid: its buffer ID names no buffer of the store (or the
    // store was destroyed), or its `drm_info` or `side_data` is invalid.
    pub const INVALID_SAMPLE: Self = Self(4);
    // The player has no stream of that media type.
    pub const NO_STREAM: Self = Self(5);
    // The end of the stream was already written: seek() resets it.
    pub const END_OF_STREAM_WRITTEN: Self = Self(6);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// How decoded video frames are composited.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerOutputMode(pub(crate) u32);

impl CobaltPlayerOutputMode {
    // Player produces a texture that the client draws each frame.
    pub const DECODE_TO_TEXTURE: Self = Self(0);
    // Video renders on a background layer behind the graphics plane; the client
    // punches a transparent hole for it to show through.
    pub const PUNCH_OUT: Self = Self(1);
    // No/invalid output mode.
    pub const INVALID: Self = Self(2);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Snapshot of current playback state.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerInfo {
    // Current playback position in microseconds.
    pub current_media_timestamp: i64,
    // Known media duration in microseconds (or NO_DURATION).
    pub duration: i64,
    // Media start date in microseconds since 1601-01-01 UTC.
    pub start_date: i64,
    // Displayed frame dimensions in pixels, or 0 if unavailable.
    pub frame_width: i32,
    pub frame_height: i32,
    // True if playback is paused.
    pub is_paused: bool,
    // Current volume in [0.0, 1.0].
    pub volume: f64,
    // Total video frames received since player creation.
    pub total_video_frames: i32,
    // Decoded video frames dropped before presentation.
    pub dropped_video_frames: i32,
    // Video frames that failed to decode.
    pub corrupted_video_frames: i32,
    // Current playback rate (1.0 = normal speed).
    pub playback_rate: f64,
}

// Platform-defined per-player experimental setting (e.g.,
// "Media.EnableFlushDuringSeek"). Use `value = 1` to enable boolean features.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerExperimentalFeature<'a> {
    pub key: Str<'a>,
    pub value: i64,
}

// Format of video sample side data.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerSampleSideDataType(pub(crate) u32);

impl CobaltPlayerSampleSideDataType {
    // Matroska/WebM BlockAdditional: 8-byte big-endian BlockAddID followed by
    // the BlockAdditional payload.
    pub const MATROSKA_BLOCK_ADDITIONAL: Self = Self(0);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// Optional binary side data attached to a video sample.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerSampleSideData<'a> {
    pub side_data_type: CobaltPlayerSampleSideDataType,
    pub data: Slice<'a, u8>,
}

// Single encoded audio frame.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerAudioSample<'a> {
    // Buffer ID in the player's buffer store.
    pub buffer: CobaltBufferStoreBufferId,
    // Presentation timestamp in microseconds.
    pub timestamp: i64,
    // Microseconds to trim from the start and end of the sample.
    pub discarded_duration_from_front: i64,
    pub discarded_duration_from_back: i64,
    // Decryption metadata if encrypted.
    pub drm_info: Option<&'a CobaltDrmSampleInfo<'a>>,
}

// Video sample consisting of one or more complete NAL units.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerVideoSample<'a> {
    // Buffer ID in the player's buffer store.
    pub buffer: CobaltBufferStoreBufferId,
    // Presentation timestamp in microseconds.
    pub timestamp: i64,
    // True for key frames (AVC key frames must begin with SPS and PPS NALUs).
    pub is_key_frame: bool,
    // Optional side data, copied during write_video_samples().
    pub side_data: Option<&'a CobaltPlayerSampleSideData<'a>>,
    // Decryption metadata if encrypted.
    pub drm_info: Option<&'a CobaltDrmSampleInfo<'a>>,
}

// Reports that the decoder of `media_type` is ready for more input
// (NEEDS_DATA). The guest answers each report with one call for that
// `media_type`: write_audio_samples(), write_video_samples() or
// write_end_of_stream(). It may answer inside the callback or later, and the
// player reports again once it is ready for more. The first report follows the
// first seek(). A seek() cancels a report that is not yet answered: the guest
// then waits for the next one.
// typedef void DecoderStatusCallback(Handle player, media::Type media_type,
//                                    DecoderState state);
pub struct CobaltPlayerDecoderStatusCallback {
    pub(crate) id: u32,
}

impl CobaltPlayerDecoderStatusCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, CobaltMediaType, CobaltPlayerDecoderState) + 'static,
    ) -> CobaltPlayerDecoderStatusCallback {
        player_glue::new_cobalt_player_decoder_status_callback(f)
    }
}

// Reports playback state transitions. After seek(), stale transitions from
// before the seek are suppressed, except INITIALIZED which is always
// delivered.
// typedef void StatusCallback(Handle player, State state);
pub struct CobaltPlayerStatusCallback {
    pub(crate) id: u32,
}

impl CobaltPlayerStatusCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, CobaltPlayerState) + 'static,
    ) -> CobaltPlayerStatusCallback {
        player_glue::new_cobalt_player_status_callback(f)
    }
}

// Reports a fatal player error with an optional human-readable `message`, at
// most once per player. Playback stops and subsequent imports are no-ops;
// destroy the player.
// typedef void ErrorCallback(Handle player, Error error, string message);
pub struct CobaltPlayerErrorCallback {
    pub(crate) id: u32,
}

impl CobaltPlayerErrorCallback {
    pub fn new(
        f: impl FnMut(CobaltRuntimeHandle, CobaltPlayerError, &str) + 'static,
    ) -> CobaltPlayerErrorCallback {
        player_glue::new_cobalt_player_error_callback(f)
    }
}

// Imports: app code calls these.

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
#[inline]
pub fn cobalt_player_create(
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
    player_glue::cobalt_player_create(
        buffer_store,
        drm_system,
        video_surface_id,
        audio_stream_info,
        video_stream_info,
        output_mode,
        experimental_features,
        decoder_status_callback,
        status_callback,
        error_callback,
        error_message,
    )
}

// Returns the platform's preferred output mode for the given configuration
// (same argument rules as create()). If `output_mode` is not INVALID and is
// supported, returns it; otherwise returns the platform default. Returns
// INVALID if arguments are invalid. Does not check codec playability.
// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
#[inline]
pub fn cobalt_player_get_preferred_output_mode(
    drm_system: CobaltRuntimeHandle,
    audio_stream_info: &CobaltMediaAudioStreamInfo<'_>,
    video_stream_info: &CobaltMediaVideoStreamInfo<'_>,
    output_mode: CobaltPlayerOutputMode,
) -> CobaltPlayerOutputMode {
    player_glue::cobalt_player_get_preferred_output_mode(
        drm_system,
        audio_stream_info,
        video_stream_info,
        output_mode,
    )
}

// Destroys `player`, invalidating its handle. No further callbacks will run.
// MODULE_IMPORT void destroy(Handle player);
#[inline]
pub fn cobalt_player_destroy(player: CobaltRuntimeHandle) {
    player_glue::cobalt_player_destroy(player)
}

// Stops playback, flushes decoders and the samples written to them, and
// transitions to PREROLLING targeting `seek_to_timestamp` (microseconds;
// negative values clamp to 0). Must be called before writing the first sample:
// the decoders ask for data after it. Buffered data remains in the buffer
// store. May be called while a previous seek is pending.
// MODULE_IMPORT void seek(Handle player, int64_t seek_to_timestamp);
#[inline]
pub fn cobalt_player_seek(player: CobaltRuntimeHandle, seek_to_timestamp: i64) {
    player_glue::cobalt_player_seek(player, seek_to_timestamp)
}

// Updates the stream configuration for subsequently written audio samples
// (e.g., bitrate or codec switch; check media::can_change_type() before
// changing codecs). Previously written samples keep their original info.
// No-op if the player has no audio track or `codec` is NONE/invalid.
// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
#[inline]
pub fn cobalt_player_update_audio_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaAudioStreamInfo<'_>,
) {
    player_glue::cobalt_player_update_audio_stream_info(player, stream_info)
}

// Updates the stream configuration for subsequently written video samples,
// with the same semantics as update_audio_stream_info().
// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
#[inline]
pub fn cobalt_player_update_video_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaVideoStreamInfo<'_>,
) {
    player_glue::cobalt_player_update_video_stream_info(player, stream_info)
}

// Writes audio `samples` to the decoder, using the player's current audio
// stream info, in answer to a DecoderStatusCallback for audio. Takes 1 to
// get_maximum_number_of_samples_per_write() samples. Buffers may be reused
// across writes or seeks. Returns WRITTEN, or why nothing was written.
// MODULE_IMPORT WriteResult write_audio_samples(Handle player,
//                                               ARRAY(AudioSample) samples);
#[inline]
pub fn cobalt_player_write_audio_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerAudioSample<'_>],
) -> CobaltPlayerWriteResult {
    player_glue::cobalt_player_write_audio_samples(player, samples)
}

// Writes video `samples`, with the same semantics as write_audio_samples().
// MODULE_IMPORT WriteResult write_video_samples(Handle player,
//                                               ARRAY(VideoSample) samples);
#[inline]
pub fn cobalt_player_write_video_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerVideoSample<'_>],
) -> CobaltPlayerWriteResult {
    player_glue::cobalt_player_write_video_samples(player, samples)
}

// Marks the end of the `media_type` stream, in answer to a
// DecoderStatusCallback for it; no more samples may be written for the stream
// until seek() resets it. Returns WRITTEN, or why nothing was written.
// MODULE_IMPORT WriteResult write_end_of_stream(Handle player,
//                                               media::Type media_type);
#[inline]
pub fn cobalt_player_write_end_of_stream(
    player: CobaltRuntimeHandle,
    media_type: CobaltMediaType,
) -> CobaltPlayerWriteResult {
    player_glue::cobalt_player_write_end_of_stream(player, media_type)
}

// Returns the most samples that one write_audio_samples() or
// write_video_samples() call may hold for `media_type`: at least 1, and fixed
// for the player's lifetime. Returns 0 if the player has no such track.
// MODULE_IMPORT uint32_t get_maximum_number_of_samples_per_write(
//     Handle player, media::Type media_type);
#[inline]
pub fn cobalt_player_get_maximum_number_of_samples_per_write(
    player: CobaltRuntimeHandle,
    media_type: CobaltMediaType,
) -> u32 {
    player_glue::cobalt_player_get_maximum_number_of_samples_per_write(player, media_type)
}

// Sets the video rectangle in graphics-plane coordinates for the next frame
// (PUNCH_OUT only; higher `z_index` renders on top). Safe to call every frame.
// No-op if `width` or `height` is negative, or once the paired surface takes
// over positioning.
// MODULE_IMPORT void set_bounds(Handle player, int32_t z_index, int32_t x,
//                               int32_t y, int32_t width, int32_t height);
#[inline]
pub fn cobalt_player_set_bounds(
    player: CobaltRuntimeHandle,
    z_index: i32,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
) {
    player_glue::cobalt_player_set_bounds(player, z_index, x, y, width, height)
}

// Sets the playback speed (1.0 = normal, 0.0 = paused; clamped to
// [0.0, 16.0]). Returns false without changing the rate if unsupported or NaN.
// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
#[inline]
pub fn cobalt_player_set_playback_rate(player: CobaltRuntimeHandle, playback_rate: f64) -> bool {
    player_glue::cobalt_player_set_playback_rate(player, playback_rate)
}

// Sets playback volume in [0.0, 1.0] (clamped; NaN is ignored).
// MODULE_IMPORT void set_volume(Handle player, double volume);
#[inline]
pub fn cobalt_player_set_volume(player: CobaltRuntimeHandle, volume: f64) {
    player_glue::cobalt_player_set_volume(player, volume)
}

// Writes the current playback state into `info` (cheap; safe to poll often).
// Zero-fills `info` if the player is in an error state.
// MODULE_IMPORT void get_info(Handle player, Info* info);
#[inline]
pub fn cobalt_player_get_info(player: CobaltRuntimeHandle, info: &mut CobaltPlayerInfo) {
    player_glue::cobalt_player_get_info(player, info)
}
