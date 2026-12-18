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

use crate::buffer_store::CobaltBufferStoreBufferId;
use crate::drm::CobaltDrmSampleInfo;
use crate::media::{CobaltMediaAudioStreamInfo, CobaltMediaType, CobaltMediaVideoStreamInfo};
use crate::player_glue;
use crate::runtime::CobaltRuntimeHandle;

// The duration of media whose duration is not known, such as a live stream.
pub const COBALT_PLAYER_NO_DURATION: i64 = -1;

// Whether a decoder can take more samples.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerDecoderState(pub u32);

impl CobaltPlayerDecoderState {
    // The decoder asks for more samples.
    pub const NEEDS_DATA: Self = Self(0);
}

// The state of the playback.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerState(pub u32);

impl CobaltPlayerState {
    // The player has just been made. It expects a call of seek(), to start
    // prerolling.
    pub const INITIALIZED: Self = Self(0);
    // The player collects enough data to fill its pipeline, before it starts
    // to present. After the first preroll there is always a video frame to
    // show, also when a seek makes the player preroll again.
    pub const PREROLLING: Self = Self(1);
    // The player presents media: it plays, or it is paused. This state says
    // that the preroll has ended.
    pub const PRESENTING: Self = Self(2);
    // The player presents media, and is paused at the end of the stream.
    pub const END_OF_STREAM: Self = Self(3);
    // The player is destroyed. The app is not told: no callback of a player
    // runs after destroy().
    pub const DESTROYED: Self = Self(4);
}

#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerError(pub u32);

impl CobaltPlayerError {
    // The player can't decode the media. A player also says it when it can't
    // go on for another reason, which the message of the callback says: its
    // buffer store is destroyed, for example.
    pub const DECODE: Self = Self(0);
    // What the player can play has changed, likely because the system has
    // changed: an external GPU that decodes VP9 has been taken away, for
    // example. The app can try the playback again, maybe with another codec.
    // A player also says it when the app is concealed. From then on it plays
    // nothing, and an import does nothing with it, as with a handle that is
    // not one of a player. The app destroys it, and makes a new player when
    // the app is shown again.
    pub const CAPABILITY_CHANGED: Self = Self(1);
}

// How the decoded video frames are output.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerOutputMode(pub u32);

impl CobaltPlayerOutputMode {
    // The player makes a texture that the client draws each frame.
    pub const DECODE_TO_TEXTURE: Self = Self(0);
    // The platform shows the video on a layer far in the background, and puts
    // the graphics plane on top of it. The client punches a hole of alpha out
    // of the graphics plane, for the video to show through.
    pub const PUNCH_OUT: Self = Self(1);
    // Not an output mode.
    pub const INVALID: Self = Self(2);
}

// The state of a playback at one moment.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerInfo {
    // The position of the playback, as exact as it can be, in microseconds.
    pub current_media_timestamp: i64,
    // The duration of the media, as far as it is known, in microseconds.
    pub duration: i64,
    // The start date of the media, in microseconds since 1601-01-01 UTC.
    pub start_date: i64,
    // The size of the frame that is shown, in pixels. 0 if the player does not
    // give it.
    pub frame_width: i32,
    pub frame_height: i32,
    // Whether the playback is paused.
    pub is_paused: bool,
    // The volume of the player, from 0 to 1.
    pub volume: f64,
    // The video frames that the player has got since it was made.
    pub total_video_frames: i32,
    // The video frames that were decoded but not shown since then.
    pub dropped_video_frames: i32,
    // The video frames that could not be decoded since then.
    pub corrupted_video_frames: i32,
    // The rate of the playback: 1.0 is the normal speed.
    pub playback_rate: f64,
}

// A setting of the platform that is tried out, for one player: an
// experimental feature. `key` is its name, such as
// "Media.EnableFlushDuringSeek": the names are those of the platform, and
// they come and go with its versions. `value` is 1 to turn on a feature that
// is on or off, and else the number of the feature.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerExperimentalFeature<'a> {
    pub key: &'a str,
    pub value: i64,
}

// Where the side data of a sample comes from.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltPlayerSampleSideDataType(pub u32);

impl CobaltPlayerSampleSideDataType {
    // The BlockAdditional data of a Matroska or WebM container. Its first 8
    // bytes are the BlockAddID, in big-endian order, and the content of the
    // BlockAdditional follows.
    pub const MATROSKA_BLOCK_ADDITIONAL: Self = Self(0);
}

// Side data of a video sample: binary data that comes with it.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerSampleSideData<'a> {
    pub side_data_type: CobaltPlayerSampleSideDataType,
    pub data: &'a [u8],
}

// An audio sample: a whole audio frame.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerAudioSample<'a> {
    // The buffer that has the data of the sample, in the buffer store of the
    // player.
    pub buffer: CobaltBufferStoreBufferId,
    // The timestamp of the sample, in microseconds.
    pub timestamp: i64,
    // How much of the sample is not played, at its start and at its end, in
    // microseconds.
    pub discarded_duration_from_front: i64,
    pub discarded_duration_from_back: i64,
    // What decrypts the sample: one element if the sample is encrypted, and
    // none if it is not.
    pub drm_info: &'a [CobaltDrmSampleInfo<'a>],
}

// A video sample: a sequence of whole NAL units.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltPlayerVideoSample<'a> {
    // The buffer that has the data of the sample, in the buffer store of the
    // player.
    pub buffer: CobaltBufferStoreBufferId,
    // The timestamp of the sample, in microseconds.
    pub timestamp: i64,
    // Whether the sample is a key frame. An AVC key frame starts with the SPS
    // and PPS NAL units.
    pub is_key_frame: bool,
    // The side data of the sample: one element if the sample has side data,
    // and none if it has not. The player copies it in write_video_samples().
    pub side_data: &'a [CobaltPlayerSampleSideData<'a>],
    // What decrypts the sample: one element if the sample is encrypted, and
    // none if it is not.
    pub drm_info: &'a [CobaltDrmSampleInfo<'a>],
}

// Not used right now: the player never runs it. The player takes samples
// ahead of time, and gives them to its decoders by itself when they ask.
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

// Says that the state of the playback has changed. After a call of seek(),
// it says nothing more of the playback before that call, but for
// INITIALIZED, which the app is always told.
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

// Says that the player has an error. `message` says more about it, for a
// person to read: it can be empty. From the error on, the player plays
// nothing, and an import does nothing with it: the app destroys it.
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
    )
}

// Gives the output mode that the platform prefers for a playback.
// `drm_system`, `audio_stream_info` and `video_stream_info` are as those of
// create(). If `output_mode` is INVALID, the app has no wish. If not, the
// result is that mode if the platform supports it, and else as with INVALID.
// It does not say whether the media can be played. The result is INVALID if
// `drm_system` or a stream info is not what create() takes.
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

// Destroys a player, with everything that it has. No callback of the player
// runs after it, and the handle is not one of a player any more.
// MODULE_IMPORT void destroy(Handle player);
#[inline]
pub fn cobalt_player_destroy(player: CobaltRuntimeHandle) {
    player_glue::cobalt_player_destroy(player)
}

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
#[inline]
pub fn cobalt_player_seek(player: CobaltRuntimeHandle, seek_to_timestamp: i64) {
    player_glue::cobalt_player_seek(player, seek_to_timestamp)
}

// Tells the player that the audio samples that are written from now on are
// of the stream `stream_info`, as when the app goes to another bitrate or
// codec. media::can_change_type() says whether the platform allows the
// change: the app asks it before it changes the codec. The samples that
// were written before keep the stream info that the player had then. Nothing
// changes if the codec of `stream_info` is NONE or is not a codec of the
// enum, or if the player was made with no audio track.
// MODULE_IMPORT void update_audio_stream_info(
//     Handle player, media::AudioStreamInfo stream_info);
#[inline]
pub fn cobalt_player_update_audio_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaAudioStreamInfo<'_>,
) {
    player_glue::cobalt_player_update_audio_stream_info(player, stream_info)
}

// Tells the player the stream of the video samples that are written from now
// on, as update_audio_stream_info() does for audio.
// MODULE_IMPORT void update_video_stream_info(
//     Handle player, media::VideoStreamInfo stream_info);
#[inline]
pub fn cobalt_player_update_video_stream_info(
    player: CobaltRuntimeHandle,
    stream_info: &CobaltMediaVideoStreamInfo<'_>,
) {
    player_glue::cobalt_player_update_video_stream_info(player, stream_info)
}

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
#[inline]
pub fn cobalt_player_write_audio_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerAudioSample<'_>],
) {
    player_glue::cobalt_player_write_audio_samples(player, samples)
}

// Writes video samples to the player, as write_audio_samples() does for
// audio. The player also has an error if the `side_data` of a sample has
// more than one element, or one whose type is not of the enum.
// MODULE_IMPORT void write_video_samples(Handle player,
//                                        ARRAY(VideoSample) samples);
#[inline]
pub fn cobalt_player_write_video_samples(
    player: CobaltRuntimeHandle,
    samples: &[CobaltPlayerVideoSample<'_>],
) {
    player_glue::cobalt_player_write_video_samples(player, samples)
}

// Tells the player that the stream of `media_type` has no more samples
// after those that were written: the player takes no more of them. A call
// of seek() undoes it, as it does the samples that were written.
// MODULE_IMPORT void write_end_of_stream(Handle player,
//                                        media::Type media_type);
#[inline]
pub fn cobalt_player_write_end_of_stream(player: CobaltRuntimeHandle, media_type: CobaltMediaType) {
    player_glue::cobalt_player_write_end_of_stream(player, media_type)
}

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

// Sets the rate of the playback: 1.0 is the normal speed, and 0.0 pauses.
// A rate below 0.0 counts as 0.0, and a rate above 16.0 as 16.0. The result
// is false if the player can't play at that rate.
// MODULE_IMPORT bool set_playback_rate(Handle player, double playback_rate);
#[inline]
pub fn cobalt_player_set_playback_rate(player: CobaltRuntimeHandle, playback_rate: f64) -> bool {
    player_glue::cobalt_player_set_playback_rate(player, playback_rate)
}

// Sets the volume of the player, from 0.0, which is silent, to 1.0. A
// volume below 0.0 counts as 0.0, and a volume above 1.0 as 1.0.
// MODULE_IMPORT void set_volume(Handle player, double volume);
#[inline]
pub fn cobalt_player_set_volume(player: CobaltRuntimeHandle, volume: f64) {
    player_glue::cobalt_player_set_volume(player, volume)
}

// Gives the state of the playback as it is now. It is cheap, and can be
// called often. The info is all zeros if the player has had an error.
// MODULE_IMPORT void get_info(Handle player, Info* info);
#[inline]
pub fn cobalt_player_get_info(player: CobaltRuntimeHandle, info: &mut CobaltPlayerInfo) {
    player_glue::cobalt_player_get_info(player, info)
}
