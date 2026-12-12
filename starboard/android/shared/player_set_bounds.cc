// Copyright 2017 The Cobalt Authors. All Rights Reserved.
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

// clang-format off
#include "starboard/player.h"
// clang-format on

#include <jni.h>

#include "starboard/android/shared/starboard_bridge.h"
#include "starboard/android/shared/video_surface_registry.h"
#include "starboard/common/log.h"
#include "starboard/common/rect.h"
#include "starboard/shared/starboard/player/player_internal.h"
#include "third_party/jni_zero/jni_zero.h"

void SbPlayerSetBounds(SbPlayer player,
                       int z_index,
                       int x,
                       int y,
                       int width,
                       int height) {
  if (!SbPlayerIsValid(player)) {
    SB_DLOG(WARNING) << "player is invalid.";
    return;
  }

  // A player with its own extra surface moves that surface, not the shared
  // one.
  if (!starboard::PunchOutSurfaceRegistry::GetInstance()->SetBounds(
          player, x, y, width, height)) {
    JNIEnv* env = jni_zero::AttachCurrentThread();
    starboard::StarboardBridge::GetInstance()->SetVideoSurfaceBounds(
        env, x, y, width, height);
  }
  player->SetBounds(z_index, starboard::Rect(x, y, width, height));
}
