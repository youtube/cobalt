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

#ifndef STARBOARD_SHARED_STARBOARD_PLAYER_FILTER_MOCK_VIDEO_DECODER_H_
#define STARBOARD_SHARED_STARBOARD_PLAYER_FILTER_MOCK_VIDEO_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <optional>

#include "starboard/decode_target.h"
#include "starboard/shared/internal_only.h"
#include "starboard/shared/starboard/player/filter/common.h"
#include "starboard/shared/starboard/player/filter/video_decoder_internal.h"
#include "starboard/shared/starboard/player/input_buffer_internal.h"
#include "testing/gmock/include/gmock/gmock.h"

namespace starboard {

class MockVideoDecoder : public VideoDecoder {
 public:
  MOCK_METHOD(void,
              Initialize,
              (const DecoderStatusCB& decoder_status_cb,
               const ErrorCB& error_cb),
              (override));
  MOCK_METHOD(size_t, GetPrerollFrameCount, (), (const, override));
  MOCK_METHOD(std::optional<int64_t>,
              GetPrerollDeadlineUs,
              (),
              (const, override));
  MOCK_METHOD(size_t, GetMaxNumberOfCachedFrames, (), (const, override));
  MOCK_METHOD(void,
              WriteInputBuffers,
              (const InputBuffers& input_buffers),
              (override));
  MOCK_METHOD(void, WriteEndOfStream, (), (override));
  MOCK_METHOD(void, Reset, (), (override));
  MOCK_METHOD(void, ResetForTeardown, (), (override));
  MOCK_METHOD(SbDecodeTarget, GetCurrentDecodeTarget, (), (override));
};

}  // namespace starboard

#endif  // STARBOARD_SHARED_STARBOARD_PLAYER_FILTER_MOCK_VIDEO_DECODER_H_
