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

// //components/external_intents/android:java transitively depends on
// //chrome/browser/flags:java (via //components/messages ->
// //components/browser_ui/widget -> //components/browser_ui/edge_to_edge).
// The real native implementations live in //chrome/browser, which Cobalt
// cannot link, so provide inert stubs to satisfy jni_zero.

#include "base/android/feature_map.h"
#include "base/containers/span.h"
#include "base/no_destructor.h"

// Java->native stubs only; the generated native->Java helpers are unused.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "chrome/browser/flags/jni_headers/ChromeFeatureMap_jni.h"
#include "chrome/browser/flags/jni_headers/ChromeSessionState_jni.h"
#pragma clang diagnostic pop

namespace chrome::android {

static jlong JNI_ChromeFeatureMap_GetNativeMap(JNIEnv* env) {
  static base::NoDestructor<base::android::FeatureMap> kFeatureMap(
      base::span<const base::Feature* const>{});
  return reinterpret_cast<jlong>(kFeatureMap.get());
}

}  // namespace chrome::android

static void JNI_ChromeSessionState_SetActivityType(JNIEnv* env, jint type) {}
static void JNI_ChromeSessionState_SetDarkModeState(JNIEnv* env, jint state) {}
static void JNI_ChromeSessionState_SetIsInMultiWindowMode(
    JNIEnv* env,
    jboolean is_in_multi_window_mode) {}
