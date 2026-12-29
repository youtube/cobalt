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

#ifndef STARBOARD_ANDROID_SHARED_VIDEO_WINDOW_H_
#define STARBOARD_ANDROID_SHARED_VIDEO_WINDOW_H_

#include <android/native_window.h>
#include <jni.h>

#include "starboard/decode_target.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

class VideoSurfaceHolder {
 public:
  // Notified when the video surface may have become available to acquire: a
  // new surface was set, or its holder released it. Called on the thread making
  // the change (e.g. the Android UI thread or a decoder thread), never while
  // the video surface is locked, so observers may call
  // IsVideoSurfaceAvailable(). Observers should only post work, e.g. via
  // JobOwner::Schedule(), as they are called with the observer list locked.
  class AvailabilityObserver {
   public:
    virtual void OnVideoSurfaceMaybeAvailable() = 0;

   protected:
    ~AvailabilityObserver() = default;
  };

  // Adds or removes an observer. An observer must be removed before it is
  // destroyed, and isn't called anymore once RemoveAvailabilityObserver()
  // returns.
  static void AddAvailabilityObserver(AvailabilityObserver* observer);
  static void RemoveAvailabilityObserver(AvailabilityObserver* observer);

  // Return true only if the video surface is available.
  static bool IsVideoSurfaceAvailable();

  // OnSurfaceDestroyed() will be invoked when surface is destroyed. When this
  // function is called, the decoder no longer owns the surface. Calling
  // AcquireVideoSurface(), ReleaseVideoSurface(), GetVideoWindowSize() or
  // ClearVideoWindow() in this function may cause dead lock.
  virtual void OnSurfaceDestroyed() = 0;

 protected:
  ~VideoSurfaceHolder() {}

  // Returns the surface which video should be rendered. Surface cannot be
  // acquired before last holder release the surface.
  jni_zero::ScopedJavaLocalRef<jobject> AcquireVideoSurface();

  // Release the surface to make the surface available for other holder.
  void ReleaseVideoSurface();

  // Returns true if the surface is held by a holder other than this one.
  bool IsVideoSurfaceHeldByAnotherHolder() const;

  // Clears the video surface on the GPU thread via |gpu_provider|, or on the
  // calling thread if |gpu_provider| is null or
  // kClearVideoSurfaceOnCallingThread is enabled.
  void CleanUpVideoSurface(SbDecodeTargetGraphicsContextProvider* gpu_provider);

  // Sets the visibility of the video surface immediately via SurfaceControl.
  void SetVideoSurfaceVisible(bool visible);

  // Shows the video surface together with the next frame rendered to it via
  // SurfaceView.applyTransactionToFrame(), falling back to showing it
  // immediately if attaching to the next frame fails.
  void ShowVideoSurfaceWithNextFrame();

  // Reset the video surface by re-creating video surface.
  void ResetVideoSurface();
};

}  // namespace starboard

#endif  // STARBOARD_ANDROID_SHARED_VIDEO_WINDOW_H_
