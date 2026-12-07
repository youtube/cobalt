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

#include "starboard/android/shared/video_surface_registry.h"

#include <map>
#include <mutex>

#include "starboard/android/shared/starboard_bridge.h"
#include "starboard/common/log.h"
#include "starboard/common/no_destructor.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {
namespace {

// Creates the extra surfaces through StarboardBridge, which adds a SurfaceView
// per surface to the activity.
class StarboardBridgeSurfaceDelegate
    : public PunchOutSurfaceRegistry::Delegate {
 public:
  void* CreateSurface(int id) override {
    JNIEnv* env = jni_zero::AttachCurrentThread();
    jni_zero::ScopedJavaLocalRef<jobject> surface =
        StarboardBridge::GetInstance()->CreateExtraVideoSurface(env, id);
    if (!surface) {
      return nullptr;
    }
    std::lock_guard lock(mutex_);
    auto& global = surfaces_[id];
    global.Reset(env, surface.obj());
    return global.obj();
  }

  void SetSurfaceBounds(int id, int x, int y, int width, int height) override {
    StarboardBridge::GetInstance()->SetExtraVideoSurfaceBounds(
        jni_zero::AttachCurrentThread(), id, x, y, width, height);
  }

  void DestroySurface(int id) override {
    StarboardBridge::GetInstance()->ReleaseExtraVideoSurface(
        jni_zero::AttachCurrentThread(), id);
    std::lock_guard lock(mutex_);
    surfaces_.erase(id);
  }

 private:
  std::mutex mutex_;
  std::map<int, jni_zero::ScopedJavaGlobalRef<jobject>> surfaces_;
};

}  // namespace

// static
PunchOutSurfaceRegistry* PunchOutSurfaceRegistry::GetInstance() {
  static NoDestructor<StarboardBridgeSurfaceDelegate> delegate;
  static NoDestructor<PunchOutSurfaceRegistry> registry(delegate.get());
  return registry.get();
}

PunchOutSurfaceRegistry::PunchOutSurfaceRegistry(Delegate* delegate)
    : delegate_(delegate) {
  SB_CHECK(delegate_);
}

PunchOutSurfaceRegistry::Reservation PunchOutSurfaceRegistry::Reserve(
    bool is_sub_player) {
  int id;
  {
    std::lock_guard lock(mutex_);
    // A sub player always goes above the main one, so it never takes the
    // shared surface, even if it is created first.
    if (!is_sub_player && !shared_reserved_) {
      shared_reserved_ = true;
      return {kSharedSurfaceId, nullptr};
    }
    id = next_id_++;
  }

  // Creating the surface may wait for another thread, so don't hold the lock.
  void* surface = delegate_->CreateSurface(id);
  if (!surface) {
    SB_LOG(ERROR) << "Could not create extra video surface " << id << ".";
    // The view may have been created even though its surface wasn't ready in
    // time, so remove it.
    delegate_->DestroySurface(id);
    std::lock_guard lock(mutex_);
    if (!shared_reserved_) {
      shared_reserved_ = true;
      return {kSharedSurfaceId, nullptr};
    }
    return {};
  }
  SB_LOG(INFO) << "Created extra video surface " << id << " for a "
               << (is_sub_player ? "sub" : "second main") << " player.";
  return {id, surface};
}

void PunchOutSurfaceRegistry::Cancel(const Reservation& reservation) {
  if (reservation.id == kSharedSurfaceId) {
    std::lock_guard lock(mutex_);
    shared_reserved_ = false;
    return;
  }
  DestroySurface(reservation.id);
}

void PunchOutSurfaceRegistry::Attach(const Reservation& reservation,
                                     SbPlayer player) {
  if (reservation.id == 0) {
    return;
  }
  std::lock_guard lock(mutex_);
  if (reservation.id == kSharedSurfaceId) {
    shared_player_ = player;
    return;
  }
  extra_surface_ids_[player] = reservation.id;
}

bool PunchOutSurfaceRegistry::SetBounds(SbPlayer player,
                                        int x,
                                        int y,
                                        int width,
                                        int height) {
  int id;
  {
    std::lock_guard lock(mutex_);
    auto it = extra_surface_ids_.find(player);
    if (it == extra_surface_ids_.end()) {
      return false;
    }
    id = it->second;
  }
  delegate_->SetSurfaceBounds(id, x, y, width, height);
  return true;
}

int PunchOutSurfaceRegistry::Detach(SbPlayer player) {
  std::lock_guard lock(mutex_);
  if (shared_reserved_ && shared_player_ == player) {
    shared_reserved_ = false;
    shared_player_ = kSbPlayerInvalid;
    return 0;
  }
  auto it = extra_surface_ids_.find(player);
  if (it == extra_surface_ids_.end()) {
    return 0;
  }
  const int id = it->second;
  extra_surface_ids_.erase(it);
  return id;
}

void PunchOutSurfaceRegistry::DestroySurface(int id) {
  if (id <= 0) {
    return;
  }
  delegate_->DestroySurface(id);
}

}  // namespace starboard
