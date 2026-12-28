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

#ifndef STARBOARD_ANDROID_SHARED_DEVICE_QUIRKS_H_
#define STARBOARD_ANDROID_SHARED_DEVICE_QUIRKS_H_

namespace starboard {

// Pure, data-driven table of Android API-level media platform quirks.
// Every threshold matches existing platform checks verbatim so callers query
// one source of truth instead of duplicating android_get_device_api_level()
// comparisons across the media pipeline.
struct DeviceQuirks {
  static constexpr int kApiLevelP = 28;
  static constexpr int kApiLevelS = 31;
  static constexpr int kApiLevelU = 34;

  // Flush-during-seek and audio-decoder reset default to enabled on API >= 34.
  bool default_flush_during_seek = false;
  bool default_reset_audio_decoder = false;
  // Pre-Android-U flush/reset stabilization delays apply only on API < 34.
  bool apply_pre_android_u_reset_flush_delays = false;
  // Tunneled video playback and tunneled passthrough require API >= 34.
  bool supports_tunnel_mode = false;
  bool supports_tunneled_passthrough = false;
  // VideoFrameTracker and MediaCodec frame-rendered callback require API >= 34.
  bool supports_video_frame_tracker = false;
  bool supports_frame_rendered_callback = false;
  // SurfaceControl transaction cleanup on teardown requires API >= 34.
  bool supports_surface_cleanup_transaction = false;
  // NDK AMediaCodec and NDK AAudio / AudioTrack require API >= 28.
  bool supports_ndk_media_codec = false;
  bool supports_ndk_audio_track = false;
  bool supports_aaudio = false;
  // Before Android S (API 31), AAudioStream_close() does not wait for the
  // callback thread and requires a short sleep before closing.
  bool needs_aaudio_close_delay = false;

  // Evaluates the quirk table for a given Android API level (pure, testable).
  static DeviceQuirks ForApiLevel(int api_level);

  // Evaluates the quirk table for the current device's Android API level.
  static DeviceQuirks ForCurrentDevice();
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_DEVICE_QUIRKS_H_
