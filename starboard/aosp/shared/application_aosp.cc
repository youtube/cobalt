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

#include "starboard/aosp/shared/application_aosp.h"

#include <android/input.h>
#include <android/native_window.h>

#include <chrono>
#include <mutex>
#include <string>

#include "starboard/aosp/shared/key_map.h"
#include "starboard/aosp/shared/window_internal.h"
#include "starboard/aosp/shared/window_surface.h"
#include "starboard/common/command_line.h"
#include "starboard/common/log.h"
#include "starboard/common/time.h"
#include "starboard/event.h"
#include "starboard/input.h"
#include "starboard/key.h"
#include "starboard/shared/starboard/audio_sink/audio_sink_internal.h"
#include "starboard/window.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

namespace {

using jni_zero::AttachCurrentThread;

// If Conceal left no window behind there is nothing for DestroyWindow() to
// release and the caller would wait for the whole timeout.
void OnConcealDispatched(void* context) {
  static_cast<ApplicationAOSP*>(context)->NotifySurfaceReleaseIfNoWindow();
}

unsigned int MetaStateToSbKeyModifiers(int meta_state) {
  unsigned int modifiers = kSbKeyModifiersNone;
  if (meta_state & AMETA_ALT_ON) {
    modifiers |= kSbKeyModifiersAlt;
  }
  if (meta_state & AMETA_CTRL_ON) {
    modifiers |= kSbKeyModifiersCtrl;
  }
  if (meta_state & AMETA_META_ON) {
    modifiers |= kSbKeyModifiersMeta;
  }
  if (meta_state & AMETA_SHIFT_ON) {
    modifiers |= kSbKeyModifiersShift;
  }
  return modifiers;
}

// Matches GoogleTest's ParseFlag(bool) semantics for --gtest_list_tests[=val].
bool IsGTestListTestsEnabled(const CommandLine* command_line) {
  if (command_line == nullptr || !command_line->HasSwitch("gtest_list_tests")) {
    return false;
  }
  const std::string value = command_line->GetSwitchValue("gtest_list_tests");
  return value.empty() ||
         (value[0] != '0' && value[0] != 'f' && value[0] != 'F');
}

}  // namespace

ApplicationAOSP::ApplicationAOSP(SbEventHandleCallback sb_event_handle_callback)
    : QueueApplication(sb_event_handle_callback) {
  g_instance.store(this, std::memory_order_release);
  starboard_bridge_->ApplicationStarted(AttachCurrentThread());
}

ApplicationAOSP::~ApplicationAOSP() {
  starboard_bridge_->ApplicationStopping(AttachCurrentThread());
  // Clear here instead of letting ~Application clear it because it runs only
  // after ~QueueApplication has already destroyed the event queue. If a JNI
  // thread would Inject() between the queue destruction and the application
  // destruction could inject into a destroyed queue. So we destroy the
  // application instance here to prevent it.
  g_instance.store(nullptr, std::memory_order_release);
}

void ApplicationAOSP::Initialize() {
  SbAudioSinkImpl::Initialize();
}

bool ApplicationAOSP::IsStartImmediate() {
  return HasWindowSurface() || IsGTestListTestsEnabled(GetCommandLine());
}

void ApplicationAOSP::OnSurfaceCreated() {
  Schedule(&ApplicationAOSP::StartIfDeferred, this, 0);
}

// static
void ApplicationAOSP::StartIfDeferred(void* context) {
  auto* application = static_cast<ApplicationAOSP*>(context);
  if (application->state() != kStateUnstarted || !HasWindowSurface()) {
    return;
  }
  SB_LOG(INFO) << "Android surface available, starting.";
  application->DispatchStart(CurrentMonotonicTime());
}

SbWindow ApplicationAOSP::CreateWindow(const SbWindowOptions* /*options*/) {
  // ReleaseWindowSurfaceAndWait() clears the surface under the same lock, so a
  // window is never created on a surface that is going away.
  std::lock_guard<std::mutex> lock(window_mutex_);
  ANativeWindow* native_window = AcquireWindowSurface();
  if (native_window == nullptr) {
    SB_LOG(ERROR) << "SbWindowCreate: no Android surface available.";
    return kSbWindowInvalid;
  }
  SbWindow window = new SbWindowPrivate();
  window->native_window = native_window;
  window_.store(window);
  return window;
}

bool ApplicationAOSP::DestroyWindow(SbWindow window) {
  if (!SbWindowIsValid(window)) {
    return false;
  }
  SbWindow expected = window;
  window_.compare_exchange_strong(expected, kSbWindowInvalid);
  {
    std::lock_guard<std::mutex> lock(window->mutex);
    // Null when RefreshWindowSurface() last ran while Android had no surface.
    if (window->native_window != nullptr) {
      ANativeWindow_release(window->native_window);
      window->native_window = nullptr;
    }
  }
  delete window;

  // The engine has let go of the surface, so a surfaceDestroyed() blocked in
  // ReleaseWindowSurfaceAndWait() can continue.
  NotifySurfaceReleased();
  return true;
}

bool ApplicationAOSP::InjectKeyEvent(int key_code,
                                     int action,
                                     int unicode_char,
                                     int meta_state) {
  SbKey sb_key = AndroidKeyCodeToSbKey(key_code);
  if (sb_key == kSbKeyUnknown) {
    return false;
  }

  SbInputData* data = new SbInputData();
  data->window = window_.load();
  data->device_type = kSbInputDeviceTypeRemote;
  // Android delivers repeats as additional ACTION_DOWN events; treat anything
  // that isn't an explicit ACTION_UP as a press.
  data->type = action != AKEY_EVENT_ACTION_UP ? kSbInputEventTypePress
                                              : kSbInputEventTypeUnpress;
  data->key = sb_key;
  data->character = static_cast<wchar_t>(unicode_char);
  data->key_modifiers = MetaStateToSbKeyModifiers(meta_state);
  Inject(new Event(kSbEventTypeInput, data,
                   &ApplicationAOSP::DeleteDestructor<SbInputData>));
  // The volume keys are reported to the app but not consumed, so Android
  // still changes the volume and shows its own indicator.
  return !SystemHandlesKeyCode(key_code);
}

void ApplicationAOSP::NotifySurfaceReleased() {
  {
    std::lock_guard<std::mutex> lock(surface_release_mutex_);
    surface_released_ = true;
  }
  surface_release_cv_.notify_all();
}

void ApplicationAOSP::NotifySurfaceReleaseIfNoWindow() {
  if (SbWindowIsValid(window_.load())) {
    return;
  }
  NotifySurfaceReleased();
}

bool ApplicationAOSP::ReleaseWindowSurfaceAndWait(int64_t timeout_usec) {
  bool has_window;
  {
    // Clear the surface first, so no new window is created on it.
    std::lock_guard<std::mutex> lock(window_mutex_);
    SetWindowSurface(nullptr);
    has_window = SbWindowIsValid(window_.load());
  }
  {
    std::lock_guard<std::mutex> lock(surface_release_mutex_);
    surface_released_ = false;
  }

  // The engine still needs to know it's concealed.
  Conceal(this, &OnConcealDispatched);

  if (!has_window) {
    // No window holds the surface, so there's nothing to wait for.
    return true;
  }

  bool released;
  {
    std::unique_lock<std::mutex> lock(surface_release_mutex_);
    released = surface_release_cv_.wait_for(
        lock, std::chrono::microseconds(timeout_usec),
        [this] { return surface_released_; });
  }
  if (!released) {
    SB_LOG(WARNING) << "Timed out waiting to release the Android surface.";
  }
  return released;
}

}  // namespace starboard
