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

#include "cobalt/wasm/host/media/player_registry.h"

#include <algorithm>
#include <utility>

#include "base/check.h"
#include "base/containers/contains.h"

namespace cobalt::wasm {

PlayerRegistry::WebPlayerClient::WebPlayerClient(uint32_t video_surface_id)
    : video_surface_id_(video_surface_id) {
  DCHECK(video_surface_id != 0);
}

PlayerRegistry::WebPlayerClient::~WebPlayerClient() {
  // The player has done it already. This only keeps the registry from having
  // a pointer to a player that is gone.
  Unregister();
}

void PlayerRegistry::WebPlayerClient::Register() {
  GetInstance().RegisterWebPlayer(video_surface_id_, this);
}

void PlayerRegistry::WebPlayerClient::Unregister() {
  GetInstance().UnregisterWebPlayer(video_surface_id_, this);
}

void PlayerRegistry::WebPlayerClient::UpdateWebPlayerBounds(
    const WasmPlayerBounds& bounds) {
  GetInstance().UpdateWebPlayerBounds(video_surface_id_, this, bounds);
}

PlayerRegistry::HostPlayerClient::HostPlayerClient(uint32_t video_surface_id)
    : video_surface_id_(video_surface_id) {}

PlayerRegistry::HostPlayerClient::~HostPlayerClient() {
  // As ~WebPlayerClient().
  Unregister();
}

void PlayerRegistry::HostPlayerClient::Register() {
  if (video_surface_id_ != 0) {
    GetInstance().RegisterHostPlayer(video_surface_id_, this);
  }
}

void PlayerRegistry::HostPlayerClient::Unregister() {
  if (video_surface_id_ != 0) {
    GetInstance().UnregisterHostPlayer(video_surface_id_, this);
  }
}

void PlayerRegistry::HostPlayerClient::UpdateHostPlayerState(
    const WasmPlayerState& state) {
  if (video_surface_id_ != 0) {
    GetInstance().UpdateHostPlayerState(video_surface_id_, this, state);
  }
}

PlayerRegistry::Entry::Entry(uint32_t video_surface_id)
    : video_surface_id(video_surface_id) {}
PlayerRegistry::Entry::Entry(Entry&&) = default;
PlayerRegistry::Entry& PlayerRegistry::Entry::operator=(Entry&&) = default;
PlayerRegistry::Entry::~Entry() = default;

PlayerRegistry::PlayerRegistry() = default;
PlayerRegistry::~PlayerRegistry() = default;

// static
PlayerRegistry& PlayerRegistry::GetInstance() {
  static base::NoDestructor<PlayerRegistry> instance;
  return *instance;
}

void PlayerRegistry::RegisterWebPlayer(uint32_t video_surface_id,
                                       WebPlayerClient* client) {
  std::optional<WasmPlayerState> state;
  {
    base::AutoLock lock(lock_);
    Entry& entry = GetEntry(video_surface_id);
    DCHECK(!base::Contains(entry.web_players, client));
    entry.web_players.push_back(client);
    state = entry.state;
  }
  // A host player came first: the web player gets what was said last. The
  // caller is the player, so this is its own thread, and the lock is not
  // needed to keep the player alive.
  if (state) {
    client->OnHostPlayerStateChanged(*state);
  }
}

void PlayerRegistry::RegisterHostPlayer(uint32_t video_surface_id,
                                        HostPlayerClient* client) {
  std::optional<WasmPlayerBounds> bounds;
  {
    base::AutoLock lock(lock_);
    Entry& entry = GetEntry(video_surface_id);
    DCHECK(!base::Contains(entry.host_players, client));
    entry.host_players.push_back(client);
    bounds = entry.bounds;
  }
  // A web player came first: the host player gets where the video is. As in
  // RegisterWebPlayer(), the lock is not needed.
  if (bounds) {
    client->OnWebPlayerBoundsChanged(*bounds);
  }
}

void PlayerRegistry::UnregisterWebPlayer(uint32_t video_surface_id,
                                         WebPlayerClient* client) {
  base::AutoLock lock(lock_);
  Entry* entry = FindEntry(video_surface_id);
  if (!entry || std::erase(entry->web_players, client) == 0) {
    return;
  }
  if (entry->web_players.empty()) {
    // A later web player says its own bounds. The host players are not told:
    // they stay where they are.
    entry->bounds.reset();
  }
  RemoveEntryIfUnused(video_surface_id);
}

void PlayerRegistry::UnregisterHostPlayer(uint32_t video_surface_id,
                                          HostPlayerClient* client) {
  base::AutoLock lock(lock_);
  Entry* entry = FindEntry(video_surface_id);
  if (!entry || std::erase(entry->host_players, client) == 0) {
    return;
  }
  if (entry->host_players.empty() && entry->state) {
    // The web players knew of a host player, and there is none any more:
    // they get the default state. They are called with the lock held, which
    // keeps them alive: a web player that unregisters waits for the lock.
    entry->state.reset();
    for (WebPlayerClient* web_player : entry->web_players) {
      web_player->OnHostPlayerStateChanged(WasmPlayerState());
    }
  }
  RemoveEntryIfUnused(video_surface_id);
}

void PlayerRegistry::UpdateWebPlayerBounds(uint32_t video_surface_id,
                                           WebPlayerClient* client,
                                           const WasmPlayerBounds& bounds) {
  base::AutoLock lock(lock_);
  Entry* entry = FindEntry(video_surface_id);
  if (!entry || !base::Contains(entry->web_players, client) ||
      entry->bounds == bounds) {
    return;
  }
  entry->bounds = bounds;
  // The host players are called with the lock held, which keeps them alive.
  for (HostPlayerClient* host_player : entry->host_players) {
    host_player->OnWebPlayerBoundsChanged(bounds);
  }
}

void PlayerRegistry::UpdateHostPlayerState(uint32_t video_surface_id,
                                           HostPlayerClient* client,
                                           const WasmPlayerState& state) {
  base::AutoLock lock(lock_);
  Entry* entry = FindEntry(video_surface_id);
  if (!entry || !base::Contains(entry->host_players, client) ||
      entry->state == state) {
    return;
  }
  entry->state = state;
  // The web players are called with the lock held, which keeps them alive.
  for (WebPlayerClient* web_player : entry->web_players) {
    web_player->OnHostPlayerStateChanged(state);
  }
}

PlayerRegistry::Entry* PlayerRegistry::FindEntry(uint32_t video_surface_id) {
  auto it =
      std::ranges::find(entries_, video_surface_id, &Entry::video_surface_id);
  return it == entries_.end() ? nullptr : &*it;
}

PlayerRegistry::Entry& PlayerRegistry::GetEntry(uint32_t video_surface_id) {
  if (Entry* entry = FindEntry(video_surface_id)) {
    return *entry;
  }
  return entries_.emplace_back(video_surface_id);
}

void PlayerRegistry::RemoveEntryIfUnused(uint32_t video_surface_id) {
  std::erase_if(entries_, [video_surface_id](const Entry& entry) {
    return entry.video_surface_id == video_surface_id &&
           entry.web_players.empty() && entry.host_players.empty();
  });
}

}  // namespace cobalt::wasm
