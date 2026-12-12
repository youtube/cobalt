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

#include "starboard/android/shared/starboard_bridge.h"
#include "starboard/android/shared/video_surface_registry.h"
#include "starboard/shared/starboard/player/player_internal.h"
#include "third_party/jni_zero/jni_zero.h"

void SbPlayerDestroy(SbPlayer player) {
  if (!SbPlayerIsValid(player)) {
    return;
  }

  // This has to be done before |player| is deleted, as a new player may be
  // allocated at the same address afterwards, and must not be affected.
  starboard::StarboardBridge::GetInstance()->RemoveActivePlayer(
      jni_zero::AttachCurrentThread(), player);
  // Likewise, detach |player|'s extra video surface, if it has one. The surface
  // is destroyed after |player|, and so its video decoder, is deleted.
  auto* registry = starboard::PunchOutSurfaceRegistry::GetInstance();
  const int extra_surface_id = registry->Detach(player);

  delete player;
  registry->DestroySurface(extra_surface_id);
}
