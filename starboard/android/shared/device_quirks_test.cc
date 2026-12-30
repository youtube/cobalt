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

#include "starboard/android/shared/device_quirks.h"

#include <android/api-level.h>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

TEST(DeviceQuirksTest, PreApi28DisablesNdkAndAndroidUFeatures) {
  const DeviceQuirks quirks = DeviceQuirks::ForApiLevel(27);
  EXPECT_FALSE(quirks.supports_ndk_media_codec);
  EXPECT_FALSE(quirks.supports_ndk_audio_track);
  EXPECT_FALSE(quirks.supports_aaudio);
  EXPECT_TRUE(quirks.needs_aaudio_close_delay);
  EXPECT_FALSE(quirks.default_flush_during_seek);
  EXPECT_FALSE(quirks.default_reset_audio_decoder);
  EXPECT_TRUE(quirks.apply_pre_android_u_reset_flush_delays);
  EXPECT_FALSE(quirks.supports_tunnel_mode);
  EXPECT_FALSE(quirks.supports_tunneled_passthrough);
  EXPECT_FALSE(quirks.supports_video_frame_tracker);
  EXPECT_FALSE(quirks.supports_frame_rendered_callback);
  EXPECT_FALSE(quirks.supports_surface_cleanup_transaction);
}

TEST(DeviceQuirksTest, Api28And30EnableNdkAndRequirePreSAndPreUQuirks) {
  for (int api_level : {28, 30}) {
    const DeviceQuirks quirks = DeviceQuirks::ForApiLevel(api_level);
    EXPECT_TRUE(quirks.supports_ndk_media_codec);
    EXPECT_TRUE(quirks.supports_ndk_audio_track);
    EXPECT_TRUE(quirks.supports_aaudio);
    EXPECT_TRUE(quirks.needs_aaudio_close_delay);
    EXPECT_FALSE(quirks.default_flush_during_seek);
    EXPECT_FALSE(quirks.default_reset_audio_decoder);
    EXPECT_TRUE(quirks.apply_pre_android_u_reset_flush_delays);
    EXPECT_FALSE(quirks.supports_tunnel_mode);
    EXPECT_FALSE(quirks.supports_tunneled_passthrough);
    EXPECT_FALSE(quirks.supports_video_frame_tracker);
    EXPECT_FALSE(quirks.supports_frame_rendered_callback);
    EXPECT_FALSE(quirks.supports_surface_cleanup_transaction);
  }
}

TEST(DeviceQuirksTest, Api31And33DropAaudioCloseDelayButKeepPreUQuirks) {
  for (int api_level : {31, 33}) {
    const DeviceQuirks quirks = DeviceQuirks::ForApiLevel(api_level);
    EXPECT_TRUE(quirks.supports_ndk_media_codec);
    EXPECT_TRUE(quirks.supports_ndk_audio_track);
    EXPECT_TRUE(quirks.supports_aaudio);
    EXPECT_FALSE(quirks.needs_aaudio_close_delay);
    EXPECT_FALSE(quirks.default_flush_during_seek);
    EXPECT_FALSE(quirks.default_reset_audio_decoder);
    EXPECT_TRUE(quirks.apply_pre_android_u_reset_flush_delays);
    EXPECT_FALSE(quirks.supports_tunnel_mode);
    EXPECT_FALSE(quirks.supports_tunneled_passthrough);
    EXPECT_FALSE(quirks.supports_video_frame_tracker);
    EXPECT_FALSE(quirks.supports_frame_rendered_callback);
    EXPECT_FALSE(quirks.supports_surface_cleanup_transaction);
  }
}

TEST(DeviceQuirksTest, Api34AndAboveEnableAndroidUDefaultsAndCapabilities) {
  for (int api_level : {34, 35}) {
    const DeviceQuirks quirks = DeviceQuirks::ForApiLevel(api_level);
    EXPECT_TRUE(quirks.supports_ndk_media_codec);
    EXPECT_TRUE(quirks.supports_ndk_audio_track);
    EXPECT_TRUE(quirks.supports_aaudio);
    EXPECT_FALSE(quirks.needs_aaudio_close_delay);
    EXPECT_TRUE(quirks.default_flush_during_seek);
    EXPECT_TRUE(quirks.default_reset_audio_decoder);
    EXPECT_FALSE(quirks.apply_pre_android_u_reset_flush_delays);
    EXPECT_TRUE(quirks.supports_tunnel_mode);
    EXPECT_TRUE(quirks.supports_tunneled_passthrough);
    EXPECT_TRUE(quirks.supports_video_frame_tracker);
    EXPECT_TRUE(quirks.supports_frame_rendered_callback);
    EXPECT_TRUE(quirks.supports_surface_cleanup_transaction);
  }
}

TEST(DeviceQuirksTest, ForCurrentDeviceMatchesAndroidGetDeviceApiLevel) {
  const DeviceQuirks current = DeviceQuirks::ForCurrentDevice();
  const DeviceQuirks expected =
      DeviceQuirks::ForApiLevel(android_get_device_api_level());
  EXPECT_EQ(current.default_flush_during_seek,
            expected.default_flush_during_seek);
  EXPECT_EQ(current.default_reset_audio_decoder,
            expected.default_reset_audio_decoder);
  EXPECT_EQ(current.apply_pre_android_u_reset_flush_delays,
            expected.apply_pre_android_u_reset_flush_delays);
  EXPECT_EQ(current.supports_tunnel_mode, expected.supports_tunnel_mode);
  EXPECT_EQ(current.supports_tunneled_passthrough,
            expected.supports_tunneled_passthrough);
  EXPECT_EQ(current.supports_video_frame_tracker,
            expected.supports_video_frame_tracker);
  EXPECT_EQ(current.supports_frame_rendered_callback,
            expected.supports_frame_rendered_callback);
  EXPECT_EQ(current.supports_surface_cleanup_transaction,
            expected.supports_surface_cleanup_transaction);
  EXPECT_EQ(current.supports_ndk_media_codec,
            expected.supports_ndk_media_codec);
  EXPECT_EQ(current.supports_ndk_audio_track,
            expected.supports_ndk_audio_track);
  EXPECT_EQ(current.supports_aaudio, expected.supports_aaudio);
  EXPECT_EQ(current.needs_aaudio_close_delay,
            expected.needs_aaudio_close_delay);
}

}  // namespace
}  // namespace starboard
