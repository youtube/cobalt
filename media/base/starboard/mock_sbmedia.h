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

#ifndef MEDIA_BASE_STARBOARD_MOCK_SBMEDIA_H_
#define MEDIA_BASE_STARBOARD_MOCK_SBMEDIA_H_

#include <cstdint>

#include "media/base/starboard/sbmedia_interface.h"
#include "starboard/media.h"
#include "testing/gmock/include/gmock/gmock.h"

namespace media {

class MockSbMedia : public SbMediaInterface {
 public:
  MockSbMedia();
  ~MockSbMedia() override;

  MOCK_METHOD(SbMediaSupportType,
              CanPlayMimeAndKeySystem,
              (const char* mime, const char* key_system),
              (const, override));
  MOCK_METHOD(bool,
              CanChangeType,
              (const char* current_mime, const char* new_mime),
              (const, override));
  MOCK_METHOD(int, GetAudioOutputCount, (), (const, override));
  MOCK_METHOD(bool,
              GetAudioConfiguration,
              (int output_index, SbMediaAudioConfiguration* out_configuration),
              (const, override));
  MOCK_METHOD(int, GetBufferAllocationUnit, (), (const, override));
  MOCK_METHOD(int, GetAudioBufferBudget, (), (const, override));
  MOCK_METHOD(int64_t,
              GetBufferGarbageCollectionDurationThreshold,
              (),
              (const, override));
  MOCK_METHOD(int, GetInitialBufferCapacity, (), (const, override));
  MOCK_METHOD(bool, IsBufferPoolAllocateOnDemand, (), (const, override));
  MOCK_METHOD(int,
              GetVideoBufferBudget,
              (SbMediaVideoCodec codec,
               int resolution_width,
               int resolution_height,
               int bits_per_pixel),
              (const, override));
};

}  // namespace media

#endif  // MEDIA_BASE_STARBOARD_MOCK_SBMEDIA_H_
