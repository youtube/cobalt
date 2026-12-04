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

#include "cobalt/wasm/starboard/surface_video_size.h"

#include <cstdint>
#include <map>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/thread_annotations.h"

namespace cobalt {

namespace {

template <typename T>
struct Watcher {
  scoped_refptr<base::SequencedTaskRunner> task_runner;
  base::RepeatingCallback<void(const T&)> callback;
  uint64_t id;

  void Notify(const T& value) const {
    task_runner->PostTask(FROM_HERE, base::BindOnce(callback, value));
  }
};

struct Entry {
  bool has_surface = false;
  gfx::Size size;
  SurfaceVideoSize::Playback playback;
  std::optional<Watcher<gfx::Size>> watcher;
  std::optional<Watcher<SurfaceVideoSize::Playback>> playback_watcher;
};

class Registry {
 public:
  static Registry& Get() {
    static base::NoDestructor<Registry> registry;
    return *registry;
  }

  void SetHasSurface(const base::UnguessableToken& surface, bool has_surface) {
    base::AutoLock lock(lock_);
    auto it = entries_.try_emplace(surface).first;
    it->second.has_surface = has_surface;
    if (!has_surface) {
      it->second.size = gfx::Size();
      UpdatePlayback(it->second, SurfaceVideoSize::Playback());
    }
    EraseIfUnused(it);
  }

  bool HasSurface(const base::UnguessableToken& surface) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(surface);
    return it != entries_.end() && it->second.has_surface;
  }

  void Set(const base::UnguessableToken& surface, const gfx::Size& size) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(surface);
    if (it == entries_.end() || !it->second.has_surface ||
        it->second.size == size) {
      return;
    }
    it->second.size = size;
    if (it->second.watcher && !size.IsEmpty()) {
      it->second.watcher->Notify(size);
    }
  }

  uint64_t Watch(const base::UnguessableToken& surface,
                 SurfaceVideoSize::Callback callback) {
    base::AutoLock lock(lock_);
    Entry& entry = entries_[surface];
    const uint64_t id = next_id_++;
    entry.watcher =
        Watcher<gfx::Size>{base::SequencedTaskRunner::GetCurrentDefault(),
                           std::move(callback), id};
    if (!entry.size.IsEmpty()) {
      entry.watcher->Notify(entry.size);
    }
    return id;
  }

  void Unwatch(const base::UnguessableToken& surface, uint64_t id) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(surface);
    if (it == entries_.end() || !it->second.watcher ||
        it->second.watcher->id != id) {
      return;
    }
    it->second.watcher.reset();
    EraseIfUnused(it);
  }

  void SetPlayback(const base::UnguessableToken& surface,
                   const SurfaceVideoSize::Playback& playback) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(surface);
    if (it == entries_.end() || !it->second.has_surface) {
      return;
    }
    UpdatePlayback(it->second, playback);
  }

  uint64_t WatchPlayback(const base::UnguessableToken& surface,
                         SurfaceVideoSize::PlaybackCallback callback) {
    base::AutoLock lock(lock_);
    Entry& entry = entries_[surface];
    const uint64_t id = next_id_++;
    entry.playback_watcher = Watcher<SurfaceVideoSize::Playback>{
        base::SequencedTaskRunner::GetCurrentDefault(), std::move(callback),
        id};
    if (entry.playback != SurfaceVideoSize::Playback()) {
      entry.playback_watcher->Notify(entry.playback);
    }
    return id;
  }

  void UnwatchPlayback(const base::UnguessableToken& surface, uint64_t id) {
    base::AutoLock lock(lock_);
    auto it = entries_.find(surface);
    if (it == entries_.end() || !it->second.playback_watcher ||
        it->second.playback_watcher->id != id) {
      return;
    }
    it->second.playback_watcher.reset();
    EraseIfUnused(it);
  }

 private:
  using Entries = std::map<base::UnguessableToken, Entry>;

  void UpdatePlayback(Entry& entry, const SurfaceVideoSize::Playback& playback)
      EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    if (entry.playback == playback) {
      return;
    }
    entry.playback = playback;
    if (entry.playback_watcher) {
      entry.playback_watcher->Notify(playback);
    }
  }

  // An entry without a surface has no size and the default playback.
  void EraseIfUnused(Entries::iterator it) EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    if (!it->second.has_surface && it->second.size.IsEmpty() &&
        !it->second.watcher && !it->second.playback_watcher) {
      entries_.erase(it);
    }
  }

  base::Lock lock_;
  Entries entries_ GUARDED_BY(lock_);
  uint64_t next_id_ GUARDED_BY(lock_) = 1;
};

}  // namespace

// static
void SurfaceVideoSize::AddSurface(const base::UnguessableToken& surface) {
  Registry::Get().SetHasSurface(surface, true);
}

// static
void SurfaceVideoSize::RemoveSurface(const base::UnguessableToken& surface) {
  Registry::Get().SetHasSurface(surface, false);
}

// static
bool SurfaceVideoSize::HasSurface(const base::UnguessableToken& surface) {
  return Registry::Get().HasSurface(surface);
}

// static
void SurfaceVideoSize::Set(const base::UnguessableToken& surface,
                           const gfx::Size& size) {
  Registry::Get().Set(surface, size);
}

// static
base::ScopedClosureRunner SurfaceVideoSize::Watch(
    const base::UnguessableToken& surface,
    Callback callback) {
  const uint64_t id = Registry::Get().Watch(surface, std::move(callback));
  return base::ScopedClosureRunner(
      base::BindOnce([](const base::UnguessableToken& surface,
                        uint64_t id) { Registry::Get().Unwatch(surface, id); },
                     surface, id));
}

// static
void SurfaceVideoSize::SetPlayback(const base::UnguessableToken& surface,
                                   const Playback& playback) {
  Registry::Get().SetPlayback(surface, playback);
}

// static
base::ScopedClosureRunner SurfaceVideoSize::WatchPlayback(
    const base::UnguessableToken& surface,
    PlaybackCallback callback) {
  const uint64_t id =
      Registry::Get().WatchPlayback(surface, std::move(callback));
  return base::ScopedClosureRunner(base::BindOnce(
      [](const base::UnguessableToken& surface, uint64_t id) {
        Registry::Get().UnwatchPlayback(surface, id);
      },
      surface, id));
}

}  // namespace cobalt
