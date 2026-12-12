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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_REGISTRY_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_REGISTRY_H_

#include <map>
#include <mutex>

#include "starboard/player.h"

namespace starboard {

// Gives a second punch-out SbPlayer its own video surface.
//
// Android Starboard has a single shared video surface (video_window.cc). A
// player that can't use decode-to-texture, e.g. one playing hardware-protected
// (Widevine L1) content, needs a punch-out surface, so when two such players
// play at once the second one gets no surface: it fails with "Video surface
// does not exist", or, if it takes the shared surface first, the other player
// waits for it indefinitely. When the renderer provides a per-player
// surface_view (the AndroidOverlay path), this registry isn't used.
//
// The main punch-out player uses the shared surface. A sub player (one created
// with max_video_capabilities, e.g. the inset video in dual playback), or a
// second main player, gets its own surface instead, layered above the shared
// one and below the app UI. The layering follows the player type rather than
// the creation order (the inset player may be created first) or the z_index
// passed to SbPlayerSetBounds().
//
// SbPlayerCreate(), SbPlayerSetBounds() and SbPlayerDestroy() use the instance
// from GetInstance(), which is never destroyed. Tests create their own instance
// with a fake Delegate, which must outlive it. All methods are thread-safe: the
// state is guarded by an internal mutex, which isn't held while calling the
// Delegate, so Reserve() may block on the UI thread without holding it.
class PunchOutSurfaceRegistry {
 public:
  // Creates, moves and destroys the extra surfaces. Must not create a surface
  // on the thread that would have to create the view (e.g. the UI thread).
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // Returns a Java Surface for extra surface |id|, owned by the delegate
    // until DestroySurface(id), or nullptr if it can't be created.
    virtual void* CreateSurface(int id) = 0;
    virtual void SetSurfaceBounds(int id,
                                  int x,
                                  int y,
                                  int width,
                                  int height) = 0;
    virtual void DestroySurface(int id) = 0;
  };

  struct Reservation {
    // 0: none. kSharedSurfaceId: the shared video surface. Otherwise the id of
    // an extra surface.
    int id = 0;
    // The extra surface to pass as the player's surface_view, or nullptr for
    // the shared surface.
    void* surface = nullptr;
  };

  static constexpr int kSharedSurfaceId = -1;

  // The registry used by SbPlayerCreate(), backed by StarboardBridge.
  static PunchOutSurfaceRegistry* GetInstance();

  explicit PunchOutSurfaceRegistry(Delegate* delegate);
  PunchOutSurfaceRegistry(const PunchOutSurfaceRegistry&) = delete;
  PunchOutSurfaceRegistry& operator=(const PunchOutSurfaceRegistry&) = delete;

  // Called by SbPlayerCreate() for a punch-out player with video that has no
  // surface_view. |is_sub_player|: the player has max_video_capabilities.
  Reservation Reserve(bool is_sub_player);
  // Undoes Reserve() when the player isn't created.
  void Cancel(const Reservation& reservation);
  // Ties |reservation| to the created |player|.
  void Attach(const Reservation& reservation, SbPlayer player);
  // Moves |player|'s extra surface. Returns false if |player| doesn't have
  // one, in which case the caller moves the shared surface.
  bool SetBounds(SbPlayer player, int x, int y, int width, int height);
  // Called by SbPlayerDestroy() before |player| is deleted, as a new player
  // may get the same address afterwards. Returns the id of |player|'s extra
  // surface, to pass to DestroySurface() after it is deleted, or 0.
  int Detach(SbPlayer player);
  // Destroys extra surface |id| (no-op for ids <= 0), once the player that
  // used it, and so its video decoder, is gone.
  void DestroySurface(int id);

 private:
  Delegate* const delegate_;
  std::mutex mutex_;
  bool shared_reserved_ = false;
  SbPlayer shared_player_ = kSbPlayerInvalid;
  int next_id_ = 1;
  std::map<SbPlayer, int> extra_surface_ids_;
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_SURFACE_REGISTRY_H_
