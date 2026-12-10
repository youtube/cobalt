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

#ifndef COBALT_WASM_HOST_MEDIA_WASM_PLAYER_REGISTRY_H_
#define COBALT_WASM_HOST_MEDIA_WASM_PLAYER_REGISTRY_H_

#include <stdint.h>

#include <optional>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/thread_annotations.h"

namespace cobalt::wasm {

// What a Wasm host player tells the web players that it is paired with. The
// default one is that of no host player: no audio, no video, and nothing
// plays.
struct WasmPlayerState {
  // Whether the media of the player has an audio track, and a video track.
  bool has_audio = false;
  bool has_video = false;
  // The size of a frame of the video, in pixels. 0 if the media has no
  // video.
  int video_width = 0;
  int video_height = 0;
  // Whether the player plays: it has started to present its media, and its
  // rate is above 0. It stays true while the player gets ready again after a
  // seek, and at the end of its media, until the app pauses the player or
  // destroys it.
  bool playing = false;
  // Whether the player can be heard: it has an audio track, and a volume
  // above 0.
  bool audible = false;

  friend bool operator==(const WasmPlayerState&,
                         const WasmPlayerState&) = default;
};

// What a web player tells the Wasm host players that it is paired with:
// where the video is, as SbPlayerSetBounds() takes it. `x` and `y` are those
// of the upper left corner.
struct WasmPlayerBounds {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  int z_index = 0;

  friend bool operator==(const WasmPlayerBounds&,
                         const WasmPlayerBounds&) = default;
};

// Pairs the web player of a <video> element with a Wasm host player, by a
// number that the app gives to both: the `video_surface_id` of player.widl.
// The web player says where the video is, and the host player says what the
// element has to know of the playback.
//
// The two players have separate lives, on separate threads, and never have a
// pointer to each other. Each talks to the registry only, through its client
// class below. The registry keeps what each side said last, and gives it to
// the other side when that one registers, and on each change. So a player
// can come before the other one, and can be replaced while the other one
// stays.
//
// Most of the time a number has one web player and one host player. It can
// have more of either: the app keeps its numbers apart. Every web player of
// a number is then told what a host player of the number said last, and
// every host player what a web player said last.
//
// There is one registry in the process, and it is never destroyed. It has no
// public function: the client classes are the way to it. Its functions can
// be called on any thread. It calls a client on the thread of the player
// that said something, which is most of the time not the thread of the
// client: see the two virtual functions.
class WasmPlayerRegistry {
 public:
  // The base class of the web player.
  //
  // The registry calls the player from when it calls Register() to when it
  // calls Unregister(), on any thread. So the player calls Register() when
  // it is made in full, not before the end of its constructor, and calls
  // Unregister() before anything of it is destroyed: first in its
  // destructor.
  class WebPlayerClient {
   public:
    WebPlayerClient(const WebPlayerClient&) = delete;
    WebPlayerClient& operator=(const WebPlayerClient&) = delete;

   protected:
    // `video_surface_id` is not 0.
    explicit WebPlayerClient(uint32_t video_surface_id);
    // The player has called Unregister().
    virtual ~WebPlayerClient();

    // Registers the player with its number. If a host player of the number
    // has said its state, OnHostPlayerStateChanged() runs with it before
    // this returns.
    void Register();
    // The host players keep the bounds that they have. Nothing if the player
    // is not registered.
    void Unregister();

    // Tells the host players of the number where the video is. Nothing if
    // the player is not registered.
    void UpdateWebPlayerBounds(const WasmPlayerBounds& bounds);

   private:
    friend class WasmPlayerRegistry;

    // A host player of the number has said its state, or the number has no
    // host player any more: `state` is then the default one.
    //
    // It is called on any thread: on that of the host player, or, from
    // Register(), on that of the caller. On another thread than its own, the
    // player does nothing but post the call to its own thread. The registry
    // can have its lock, so the player must not call the registry in it.
    virtual void OnHostPlayerStateChanged(const WasmPlayerState& state) = 0;

    const uint32_t video_surface_id_;
  };

  // A base class of the Wasm host player. What WebPlayerClient says of
  // Register() and Unregister() is so here too.
  class HostPlayerClient {
   public:
    HostPlayerClient(const HostPlayerClient&) = delete;
    HostPlayerClient& operator=(const HostPlayerClient&) = delete;

   protected:
    // `video_surface_id` can be 0, which is no surface: the player is then
    // paired with nothing, and the functions below do nothing.
    explicit HostPlayerClient(uint32_t video_surface_id);
    // The player has called Unregister().
    virtual ~HostPlayerClient();

    // Registers the player with its number. If a web player of the number
    // has said its bounds, OnWebPlayerBoundsChanged() runs with them before
    // this returns.
    void Register();
    // The web players are told the default state, that of no host player, if
    // this was the last one of the number. Nothing if the player is not
    // registered.
    void Unregister();

    // Tells the web players of the number the state of this player. They
    // learn that there is a host player with the first call, and not when
    // the player registers. Nothing if the player is not registered.
    void UpdateHostPlayerState(const WasmPlayerState& state);

   private:
    friend class WasmPlayerRegistry;

    // A web player of the number has said where the video is.
    //
    // It is called on any thread: on that of the web player, or, from
    // Register(), on that of the caller. On another thread than its own, the
    // player does nothing but post the call to its own thread. The registry
    // can have its lock, so the player must not call the registry in it.
    virtual void OnWebPlayerBoundsChanged(const WasmPlayerBounds& bounds) = 0;

    const uint32_t video_surface_id_;
  };

  WasmPlayerRegistry(const WasmPlayerRegistry&) = delete;
  WasmPlayerRegistry& operator=(const WasmPlayerRegistry&) = delete;

 private:
  friend class base::NoDestructor<WasmPlayerRegistry>;

  // What the registry has for a number. It is there for as long as a player
  // has the number.
  struct Entry {
    explicit Entry(uint32_t video_surface_id);
    Entry(Entry&&);
    Entry& operator=(Entry&&);
    ~Entry();

    uint32_t video_surface_id;
    // The players that are registered with the number: one of each, most of
    // the time.
    std::vector<raw_ptr<WebPlayerClient>> web_players;
    std::vector<raw_ptr<HostPlayerClient>> host_players;
    // What a host player said last. Empty if there is no host player, or if
    // none has said anything yet.
    std::optional<WasmPlayerState> state;
    // What a web player said last. Empty if there is no web player, or if
    // none has said anything yet.
    std::optional<WasmPlayerBounds> bounds;
  };

  WasmPlayerRegistry();
  ~WasmPlayerRegistry();

  // The functions below are for the two client classes, on any thread.
  static WasmPlayerRegistry& GetInstance();

  void RegisterWebPlayer(uint32_t video_surface_id, WebPlayerClient* client);
  void RegisterHostPlayer(uint32_t video_surface_id, HostPlayerClient* client);
  // Each does nothing for a player that is not registered.
  void UnregisterWebPlayer(uint32_t video_surface_id, WebPlayerClient* client);
  void UnregisterHostPlayer(uint32_t video_surface_id,
                            HostPlayerClient* client);
  void UpdateWebPlayerBounds(uint32_t video_surface_id,
                             WebPlayerClient* client,
                             const WasmPlayerBounds& bounds);
  void UpdateHostPlayerState(uint32_t video_surface_id,
                             HostPlayerClient* client,
                             const WasmPlayerState& state);

  // The entry of a number, or null. GetEntry() makes the entry if there is
  // none.
  Entry* FindEntry(uint32_t video_surface_id) EXCLUSIVE_LOCKS_REQUIRED(lock_);
  Entry& GetEntry(uint32_t video_surface_id) EXCLUSIVE_LOCKS_REQUIRED(lock_);
  // Removes the entry of a number if no player has the number.
  void RemoveEntryIfUnused(uint32_t video_surface_id)
      EXCLUSIVE_LOCKS_REQUIRED(lock_);

  base::Lock lock_;
  // One entry for each number that is in use: one, most of the time.
  std::vector<Entry> entries_ GUARDED_BY(lock_);
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_MEDIA_WASM_PLAYER_REGISTRY_H_
