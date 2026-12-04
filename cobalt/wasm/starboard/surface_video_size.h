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

#ifndef COBALT_WASM_STARBOARD_SURFACE_VIDEO_SIZE_H_
#define COBALT_WASM_STARBOARD_SURFACE_VIDEO_SIZE_H_

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/unguessable_token.h"
#include "ui/gfx/geometry/size.h"

namespace cobalt {

// The Wasm surfaces that exist, and the size of the video on each, from its
// players' stream info. A <video> becomes a surface's hole only while the
// surface exists, and reports the size as its natural size, so the element's
// object-fit places the hole. Process-wide and thread-safe: the player host
// and the element can be on different threads.
//
// Also whether each surface's players play, which the <video> reports as its
// own playback, so that the browser's media session follows it.
class SurfaceVideoSize {
 public:
  using Callback = base::RepeatingCallback<void(const gfx::Size&)>;

  // What a surface's players do, as their host last set them.
  struct Playback {
    // A player's playback rate is above 0.
    bool playing = false;
    // Such a player's volume is above 0.
    bool audible = false;

    bool operator==(const Playback&) const = default;
  };
  using PlaybackCallback = base::RepeatingCallback<void(const Playback&)>;

  SurfaceVideoSize() = delete;

  // Called by WasmPlayerHost when it creates and destroys `surface`. Removing
  // it also forgets its size, without notifying, and resets its playback,
  // notifying: its players no longer play on it.
  static void AddSurface(const base::UnguessableToken& surface);
  static void RemoveSurface(const base::UnguessableToken& surface);
  static bool HasSurface(const base::UnguessableToken& surface);

  // Ignored for a surface that doesn't exist.
  static void Set(const base::UnguessableToken& surface, const gfx::Size& size);

  // Posts `callback` to the calling sequence with the current size, if any,
  // and with each change, until the returned runner is destroyed. A later
  // Watch() of the same surface replaces this one.
  [[nodiscard]] static base::ScopedClosureRunner Watch(
      const base::UnguessableToken& surface,
      Callback callback);

  // Ignored for a surface that doesn't exist.
  static void SetPlayback(const base::UnguessableToken& surface,
                          const Playback& playback);

  // As Watch(), for the playback: `callback` gets the current one if a player
  // plays, and each change.
  [[nodiscard]] static base::ScopedClosureRunner WatchPlayback(
      const base::UnguessableToken& surface,
      PlaybackCallback callback);
};

}  // namespace cobalt

#endif  // COBALT_WASM_STARBOARD_SURFACE_VIDEO_SIZE_H_
