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

#include "cobalt/wasm/host/media/wasm_player_registry.h"

#include <algorithm>
#include <utility>

#include "base/check.h"
#include "base/containers/contains.h"

namespace cobalt::wasm {

WasmPlayerRegistry::WebPlayerClient::WebPlayerClient(uint32_t video_surface_id)
    : video_surface_id_(video_surface_id) {
  DCHECK(video_surface_id != 0);
}

WasmPlayerRegistry::WebPlayerClient::~WebPlayerClient() {
  // The player has done it already. This only keeps the registry from having
  // a pointer to a player that is gone.
  Unregister();
}

void WasmPlayerRegistry::WebPlayerClient::Register() {
  GetInstance().RegisterWebPlayer(video_surface_id_, this);
}

void WasmPlayerRegistry::WebPlayerClient::Unregister() {
  GetInstance().UnregisterWebPlayer(video_surface_id_, this);
}

void WasmPlayerRegistry::WebPlayerClient::UpdateWebPlayerBounds(
    const WasmPlayerBounds& bounds) {
  GetInstance().UpdateWebPlayerBounds(video_surface_id_, this, bounds);
}

WasmPlayerRegistry::HostPlayerClient::HostPlayerClient(
    uint32_t video_surface_id)
    : video_surface_id_(video_surface_id) {}

WasmPlayerRegistry::HostPlayerClient::~HostPlayerClient() {
  // As ~WebPlayerClient().
  Unregister();
}

void WasmPlayerRegistry::HostPlayerClient::Register() {
  if (video_surface_id_ != 0) {
    GetInstance().RegisterHostPlayer(video_surface_id_, this);
  }
}

void WasmPlayerRegistry::HostPlayerClient::Unregister() {
  if (video_surface_id_ != 0) {
    GetInstance().UnregisterHostPlayer(video_surface_id_, this);
  }
}

void WasmPlayerRegistry::HostPlayerClient::UpdateHostPlayerState(
    const WasmPlayerState& state) {
  if (video_surface_id_ != 0) {
    GetInstance().UpdateHostPlayerState(video_surface_id_, this, state);
  }
}

WasmPlayerRegistry::Entry::Entry(uint32_t video_surface_id)
    : video_surface_id(video_surface_id) {}
WasmPlayerRegistry::Entry::Entry(Entry&&) = default;
WasmPlayerRegistry::Entry& WasmPlayerRegistry::Entry::operator=(Entry&&) =
    default;
WasmPlayerRegistry::Entry::~Entry() = default;

WasmPlayerRegistry::WasmPlayerRegistry() = default;
WasmPlayerRegistry::~WasmPlayerRegistry() = default;

// static
WasmPlayerRegistry& WasmPlayerRegistry::GetInstance() {
  static base::NoDestructor<WasmPlayerRegistry> instance;
  return *instance;
}

void WasmPlayerRegistry::RegisterWebPlayer(uint32_t video_surface_id,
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

void WasmPlayerRegistry::RegisterHostPlayer(uint32_t video_surface_id,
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

void WasmPlayerRegistry::UnregisterWebPlayer(uint32_t video_surface_id,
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

void WasmPlayerRegistry::UnregisterHostPlayer(uint32_t video_surface_id,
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

void WasmPlayerRegistry::UpdateWebPlayerBounds(uint32_t video_surface_id,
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

void WasmPlayerRegistry::UpdateHostPlayerState(uint32_t video_surface_id,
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

WasmPlayerRegistry::Entry* WasmPlayerRegistry::FindEntry(
    uint32_t video_surface_id) {
  auto it =
      std::ranges::find(entries_, video_surface_id, &Entry::video_surface_id);
  return it == entries_.end() ? nullptr : &*it;
}

WasmPlayerRegistry::Entry& WasmPlayerRegistry::GetEntry(
    uint32_t video_surface_id) {
  if (Entry* entry = FindEntry(video_surface_id)) {
    return *entry;
  }
  return entries_.emplace_back(video_surface_id);
}

void WasmPlayerRegistry::RemoveEntryIfUnused(uint32_t video_surface_id) {
  std::erase_if(entries_, [video_surface_id](const Entry& entry) {
    return entry.video_surface_id == video_surface_id &&
           entry.web_players.empty() && entry.host_players.empty();
  });
}

}  // namespace cobalt::wasm
