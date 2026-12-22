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

#ifndef COBALT_WASM_HOST_MEDIA_PLAYER_REGISTRY_H_
#define COBALT_WASM_HOST_MEDIA_PLAYER_REGISTRY_H_

#include <stdint.h>

#include <optional>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"

namespace cobalt::wasm {

// Playback state published by a Wasm host player to paired web players.
// Default-initialized state represents no active host player.
struct WasmPlayerState {
  bool has_audio = false;
  bool has_video = false;
  int video_width = 0;
  int video_height = 0;
  // True once presenting with playback rate > 0 (stays true across seek
  // preroll; false after EOS until presenting again).
  bool playing = false;
  // True when `has_audio` and volume > 0.
  bool audible = false;

  friend bool operator==(const WasmPlayerState&,
                         const WasmPlayerState&) = default;
};

// Video bounds (matching SbPlayerSetBounds()) published by a web player to
// paired Wasm host players.
struct WasmPlayerBounds {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  int z_index = 0;

  friend bool operator==(const WasmPlayerBounds&,
                         const WasmPlayerBounds&) = default;
};

// Thread-safe process-wide singleton pairing <video> web players with Wasm
// host players by `video_surface_id`. Both sides have independent lifetimes
// and threads; the registry caches the latest bounds/state and replays them on
// registration so either side may register first or be replaced.
//
// Accessed exclusively through WebPlayerClient and HostPlayerClient. Peer
// callbacks may fire on any thread while the registry lock is held.
class PlayerRegistry {
 public:
  // Base class for the <video> web player side. Subclasses must call
  // Register() only after full construction and Unregister() before tearing
  // down members accessed by OnHostPlayerStateChanged().
  class WebPlayerClient {
   public:
    WebPlayerClient(const WebPlayerClient&) = delete;
    WebPlayerClient& operator=(const WebPlayerClient&) = delete;

   protected:
    // `video_surface_id` must be non-zero.
    explicit WebPlayerClient(uint32_t video_surface_id);
    virtual ~WebPlayerClient();

    // Replays the cached host state via OnHostPlayerStateChanged() before
    // returning, if one exists.
    void Register();
    void Unregister();

    void UpdateWebPlayerBounds(const WasmPlayerBounds& bounds);

   private:
    friend class PlayerRegistry;

    // Called on any thread (possibly holding `lock_`; must not re-enter
    // PlayerRegistry). Receives default WasmPlayerState when the last host
    // player unregisters.
    virtual void OnHostPlayerStateChanged(const WasmPlayerState& state) = 0;

    const uint32_t video_surface_id_;
  };

  // Base class for the Wasm host player side. Follows the same
  // Register()/Unregister() lifecycle as WebPlayerClient.
  class HostPlayerClient {
   public:
    HostPlayerClient(const HostPlayerClient&) = delete;
    HostPlayerClient& operator=(const HostPlayerClient&) = delete;

   protected:
    // `video_surface_id == 0` disables pairing (all methods become no-ops).
    explicit HostPlayerClient(uint32_t video_surface_id);
    virtual ~HostPlayerClient();

    // Replays cached web bounds via OnWebPlayerBoundsChanged() before
    // returning, if available.
    void Register();
    // Notifies web players with default state if this was the last host player.
    void Unregister();

    void UpdateHostPlayerState(const WasmPlayerState& state);

   private:
    friend class PlayerRegistry;

    // Called on any thread (possibly holding `lock_`; must not re-enter
    // PlayerRegistry).
    virtual void OnWebPlayerBoundsChanged(const WasmPlayerBounds& bounds) = 0;

    const uint32_t video_surface_id_;
  };

  PlayerRegistry(const PlayerRegistry&) = delete;
  PlayerRegistry& operator=(const PlayerRegistry&) = delete;

 private:
  friend class base::NoDestructor<PlayerRegistry>;

  struct Entry {
    explicit Entry(uint32_t video_surface_id);
    Entry(Entry&&);
    Entry& operator=(Entry&&);
    ~Entry();

    uint32_t video_surface_id;
    std::vector<raw_ptr<WebPlayerClient>> web_players;
    std::vector<raw_ptr<HostPlayerClient>> host_players;
    std::optional<WasmPlayerState> state;
    std::optional<WasmPlayerBounds> bounds;
  };

  PlayerRegistry();
  ~PlayerRegistry();

  static PlayerRegistry& GetInstance();

  void RegisterWebPlayer(uint32_t video_surface_id, WebPlayerClient* client);
  void RegisterHostPlayer(uint32_t video_surface_id, HostPlayerClient* client);
  void UnregisterWebPlayer(uint32_t video_surface_id, WebPlayerClient* client);
  void UnregisterHostPlayer(uint32_t video_surface_id,
                            HostPlayerClient* client);
  void UpdateWebPlayerBounds(uint32_t video_surface_id,
                             WebPlayerClient* client,
                             const WasmPlayerBounds& bounds);
  void UpdateHostPlayerState(uint32_t video_surface_id,
                             HostPlayerClient* client,
                             const WasmPlayerState& state);

  Entry* FindEntry(uint32_t video_surface_id) EXCLUSIVE_LOCKS_REQUIRED(lock_);
  Entry& GetEntry(uint32_t video_surface_id) EXCLUSIVE_LOCKS_REQUIRED(lock_);
  void RemoveEntryIfUnused(uint32_t video_surface_id)
      EXCLUSIVE_LOCKS_REQUIRED(lock_);

  base::Lock lock_;
  std::vector<Entry> entries_ GUARDED_BY(lock_);
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_PLAYER_REGISTRY_H_
