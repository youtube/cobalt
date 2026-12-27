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

//! Generated from player.widl. The raw ABI of the interface `player`: Wasm
//! values and layouts only.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

use core::mem::offset_of;

use crate::drm::CobaltDrmSampleInfo;
use crate::player::{
    CobaltPlayerAudioSample, CobaltPlayerDecoderState, CobaltPlayerError,
    CobaltPlayerExperimentalFeature, CobaltPlayerInfo, CobaltPlayerOutputMode,
    CobaltPlayerSampleSideData, CobaltPlayerSampleSideDataType, CobaltPlayerState,
    CobaltPlayerVideoSample, CobaltPlayerWriteResult,
};
use crate::wire::{assert_option_layout, assert_slice_layout};

// Layouts of the structs: the size, the alignment, where each field is, and
// that an array of the struct is passed as an address and a count
// (`wire.rs`).
const _: () = {
    assert!(size_of::<CobaltPlayerInfo>() == 72 && align_of::<CobaltPlayerInfo>() == 8);
    assert!(offset_of!(CobaltPlayerInfo, current_media_timestamp) == 0);
    assert!(offset_of!(CobaltPlayerInfo, duration) == 8);
    assert!(offset_of!(CobaltPlayerInfo, start_date) == 16);
    assert!(offset_of!(CobaltPlayerInfo, frame_width) == 24);
    assert!(offset_of!(CobaltPlayerInfo, frame_height) == 28);
    assert!(offset_of!(CobaltPlayerInfo, is_paused) == 32);
    assert!(offset_of!(CobaltPlayerInfo, volume) == 40);
    assert!(offset_of!(CobaltPlayerInfo, total_video_frames) == 48);
    assert!(offset_of!(CobaltPlayerInfo, dropped_video_frames) == 52);
    assert!(offset_of!(CobaltPlayerInfo, corrupted_video_frames) == 56);
    assert!(offset_of!(CobaltPlayerInfo, playback_rate) == 64);
    assert_slice_layout::<CobaltPlayerInfo>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltPlayerExperimentalFeature>() == 16
            && align_of::<CobaltPlayerExperimentalFeature>() == 8
    );
    assert!(offset_of!(CobaltPlayerExperimentalFeature, key) == 0);
    assert!(offset_of!(CobaltPlayerExperimentalFeature, value) == 8);
    assert_slice_layout::<CobaltPlayerExperimentalFeature>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltPlayerSampleSideData>() == 12
            && align_of::<CobaltPlayerSampleSideData>() == 4
    );
    assert!(offset_of!(CobaltPlayerSampleSideData, side_data_type) == 0);
    assert!(offset_of!(CobaltPlayerSampleSideData, data) == 4);
    assert_slice_layout::<CobaltPlayerSampleSideData>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltPlayerAudioSample>() == 40 && align_of::<CobaltPlayerAudioSample>() == 8
    );
    assert!(offset_of!(CobaltPlayerAudioSample, buffer) == 0);
    assert!(offset_of!(CobaltPlayerAudioSample, timestamp) == 8);
    assert!(offset_of!(CobaltPlayerAudioSample, discarded_duration_from_front) == 16);
    assert!(offset_of!(CobaltPlayerAudioSample, discarded_duration_from_back) == 24);
    assert!(offset_of!(CobaltPlayerAudioSample, drm_info) == 32);
    assert_slice_layout::<CobaltPlayerAudioSample>(&[]);
};
const _: () = {
    assert!(
        size_of::<CobaltPlayerVideoSample>() == 32 && align_of::<CobaltPlayerVideoSample>() == 8
    );
    assert!(offset_of!(CobaltPlayerVideoSample, buffer) == 0);
    assert!(offset_of!(CobaltPlayerVideoSample, timestamp) == 8);
    assert!(offset_of!(CobaltPlayerVideoSample, is_key_frame) == 16);
    assert!(offset_of!(CobaltPlayerVideoSample, side_data) == 20);
    assert!(offset_of!(CobaltPlayerVideoSample, drm_info) == 24);
    assert_slice_layout::<CobaltPlayerVideoSample>(&[]);
};

// The types that an OPTIONAL of this interface names: a reference to one, or
// none, is passed as one address (`wire.rs`).
const _: () = assert_option_layout::<CobaltDrmSampleInfo<'_>>();
const _: () = assert_option_layout::<CobaltPlayerSampleSideData<'_>>();

// The enums: an array of the enum is passed as an address and a count too.
const _: () = assert_slice_layout::<CobaltPlayerDecoderState>(&[]);
const _: () = assert_slice_layout::<CobaltPlayerState>(&[]);
const _: () = assert_slice_layout::<CobaltPlayerError>(&[]);
const _: () = assert_slice_layout::<CobaltPlayerWriteResult>(&[]);
const _: () = assert_slice_layout::<CobaltPlayerOutputMode>(&[]);
const _: () = assert_slice_layout::<CobaltPlayerSampleSideDataType>(&[]);

// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_player")]
unsafe extern "C" {
    #[link_name = "create"]
    pub(crate) fn cobalt_player_create(
        buffer_store: u32,
        drm_system: u32,
        video_surface_id: u32,
        audio_stream_info: u32,
        video_stream_info: u32,
        output_mode: u32,
        experimental_features: u32,
        experimental_features_count: u32,
        decoder_status_callback: u32,
        status_callback: u32,
        error_callback: u32,
        error_message: u32,
    ) -> u32;
    #[link_name = "get_preferred_output_mode"]
    pub(crate) fn cobalt_player_get_preferred_output_mode(
        drm_system: u32,
        audio_stream_info: u32,
        video_stream_info: u32,
        output_mode: u32,
    ) -> u32;
    #[link_name = "destroy"]
    pub(crate) fn cobalt_player_destroy(player: u32);
    #[link_name = "seek"]
    pub(crate) fn cobalt_player_seek(player: u32, seek_to_timestamp: u64);
    #[link_name = "update_audio_stream_info"]
    pub(crate) fn cobalt_player_update_audio_stream_info(player: u32, stream_info: u32);
    #[link_name = "update_video_stream_info"]
    pub(crate) fn cobalt_player_update_video_stream_info(player: u32, stream_info: u32);
    #[link_name = "write_audio_samples"]
    pub(crate) fn cobalt_player_write_audio_samples(
        player: u32,
        samples: u32,
        samples_count: u32,
    ) -> u32;
    #[link_name = "write_video_samples"]
    pub(crate) fn cobalt_player_write_video_samples(
        player: u32,
        samples: u32,
        samples_count: u32,
    ) -> u32;
    #[link_name = "write_end_of_stream"]
    pub(crate) fn cobalt_player_write_end_of_stream(player: u32, media_type: u32) -> u32;
    #[link_name = "get_maximum_number_of_samples_per_write"]
    pub(crate) fn cobalt_player_get_maximum_number_of_samples_per_write(
        player: u32,
        media_type: u32,
    ) -> u32;
    #[link_name = "set_bounds"]
    pub(crate) fn cobalt_player_set_bounds(
        player: u32,
        z_index: u32,
        x: u32,
        y: u32,
        width: u32,
        height: u32,
    );
    #[link_name = "set_playback_rate"]
    pub(crate) fn cobalt_player_set_playback_rate(player: u32, playback_rate: f64) -> u32;
    #[link_name = "set_volume"]
    pub(crate) fn cobalt_player_set_volume(player: u32, volume: f64);
    #[link_name = "get_info"]
    pub(crate) fn cobalt_player_get_info(player: u32, info: u32);
}
