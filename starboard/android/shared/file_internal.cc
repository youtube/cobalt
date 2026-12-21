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

#include "starboard/android/shared/file_internal.h"

#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "base/android/jni_array.h"
#include "base/android/jni_string.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"
#include "starboard/common/no_destructor.h"
#include "starboard/common/string.h"
#include "third_party/jni_zero/jni_zero.h"

namespace starboard {

#if !BUILDFLAG(IS_STARBOARD)
const char* g_app_assets_dir = "/cobalt/assets";
#endif
// Representing the absolute path to the application-specific directory
// where persistent files should be stored
// (Context.getFilesDir().getAbsolutePath()). This path is used
// by Cobalt's file operations to access application-private storage.
const char* g_app_files_dir = NULL;
// Representing the absolute path to the application-specific cache directory
// on the filesystem (Context.getCacheDir().getAbsolutePath()). This directory
// is intended for temporary files that can be deleted by the system if storage
// runs low.
const char* g_app_cache_dir = NULL;
// Representing the absolute path to the directory where the application's
// native libraries are located (ApplicationInfo.nativeLibraryDir). This path
// might be used by Cobalt or underlying libraries for dynamic loading or
// related operations.
const char* g_app_lib_dir = NULL;

namespace {
using jni_zero::ScopedJavaGlobalRef;

// A ScopedJavaGlobalRef<jobject> representing the Android AssetManager
// instance. This global reference ensures the AssetManager Java object
// remains valid and accessible throughout the native application's lifetime,
// allowing native code to load assets packaged within the APK.
ScopedJavaGlobalRef<jobject> g_java_asset_manager;
AAssetManager* g_asset_manager;

// Contents of asset directories by path. They're cached, as APK assets don't
// change. Empty listings aren't cached, so only real directories are kept.
struct AssetDirCache {
  std::mutex mutex;
  std::map<std::string, std::shared_ptr<const std::vector<std::string>>>
      contents;
};

AssetDirCache& GetAssetDirCache() {
  static NoDestructor<AssetDirCache> cache;
  return *cache;
}

std::atomic<int> g_asset_dir_list_calls{0};
}  // namespace

void SbFileAndroidInitialize(ScopedJavaGlobalRef<jobject> asset_manager,
                             const std::string& files_dir,
                             const std::string& cache_dir,
                             const std::string& native_library_dir) {
  JNIEnv* env = jni_zero::AttachCurrentThread();

  SB_DCHECK(g_java_asset_manager.is_null());
  SB_DCHECK_EQ(g_asset_manager, nullptr);

  g_java_asset_manager = asset_manager;
  g_asset_manager = AAssetManager_fromJava(env, asset_manager.obj());

  SB_DCHECK_EQ(g_app_files_dir, nullptr);
  g_app_files_dir = strdup(files_dir.c_str());
  SB_DLOG(INFO) << "Files dir: " << g_app_files_dir;

  SB_DCHECK_EQ(g_app_cache_dir, nullptr);
  g_app_cache_dir = strdup(cache_dir.c_str());
  SB_DLOG(INFO) << "Cache dir: " << g_app_cache_dir;

  SB_DCHECK_EQ(g_app_lib_dir, nullptr);
  g_app_lib_dir = strdup(native_library_dir.c_str());
  SB_DLOG(INFO) << "Lib dir: " << g_app_lib_dir;
}

void SbFileAndroidTeardown() {
  {
    AssetDirCache& cache = GetAssetDirCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.contents.clear();
  }

  if (g_java_asset_manager) {
    g_java_asset_manager.Reset();
    g_asset_manager = NULL;
  }

  if (g_app_files_dir) {
    free(const_cast<char*>(g_app_files_dir));
    g_app_files_dir = NULL;
  }

  if (g_app_cache_dir) {
    free(const_cast<char*>(g_app_cache_dir));
    g_app_cache_dir = NULL;
  }

  if (g_app_lib_dir) {
    free(const_cast<char*>(g_app_lib_dir));
    g_app_lib_dir = NULL;
  }
}

bool IsAndroidAssetPath(const char* path) {
  size_t prefix_len = strlen(g_app_assets_dir);
  return path != NULL && strncmp(g_app_assets_dir, path, prefix_len) == 0 &&
         (path[prefix_len] == '/' || path[prefix_len] == '\0');
}

AAsset* OpenAndroidAsset(const char* path) {
  if (!IsAndroidAssetPath(path) || g_asset_manager == NULL) {
    return NULL;
  }
  size_t prefix_len = strlen(g_app_assets_dir);
  if (path[prefix_len] != '/' || path[prefix_len + 1] == '\0') {
    return nullptr;
  }
  const char* asset_path = path + prefix_len + 1;
  return AAssetManager_open(g_asset_manager, asset_path, AASSET_MODE_RANDOM);
}

namespace {

std::vector<std::string> ListAndroidAssetDirUncached(const char* path) {
  std::vector<std::string> names;
  if (!IsAndroidAssetPath(path) || g_java_asset_manager.is_null()) {
    return names;
  }
  g_asset_dir_list_calls++;
  const char* asset_path = path + strlen(g_app_assets_dir);
  if (*asset_path == '/') {
    asset_path++;
  }

  JNIEnv* env = jni_zero::AttachCurrentThread();
  jni_zero::ScopedJavaLocalRef<jclass> asset_manager_class =
      jni_zero::GetClass(env, "android/content/res/AssetManager");
  jmethodID list_method =
      jni_zero::MethodID::Get<jni_zero::MethodID::TYPE_INSTANCE>(
          env, asset_manager_class.obj(), "list",
          "(Ljava/lang/String;)[Ljava/lang/String;");
  jni_zero::ScopedJavaLocalRef<jstring> j_asset_path =
      base::android::ConvertUTF8ToJavaString(env, asset_path);
  jni_zero::ScopedJavaLocalRef<jobjectArray> j_names =
      jni_zero::ScopedJavaLocalRef<jobjectArray>::Adopt(
          env,
          static_cast<jobjectArray>(env->CallObjectMethod(
              g_java_asset_manager.obj(), list_method, j_asset_path.obj())));
  // On error, return "no entries".
  if (jni_zero::ClearException(env) || j_names.is_null()) {
    return names;
  }
  base::android::AppendJavaStringArrayToStringVector(env, j_names, &names);
  return names;
}

// Returns the contents of asset directory `dir`, listing it with a JNI call
// only until it is cached.
std::shared_ptr<const std::vector<std::string>> GetAssetDirContents(
    const std::string& dir) {
  AssetDirCache& cache = GetAssetDirCache();
  {
    std::lock_guard<std::mutex> lock(cache.mutex);
    auto it = cache.contents.find(dir);
    if (it != cache.contents.end()) {
      return it->second;
    }
  }
  auto contents = std::make_shared<const std::vector<std::string>>(
      ListAndroidAssetDirUncached(dir.c_str()));
  if (!contents->empty()) {
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.contents.try_emplace(dir, contents);
  }
  return contents;
}

// Returns true if each name in `relative_path` (e.g. "/fonts/a.ttf") is
// non-empty and not "." or "..".
bool IsCanonicalAssetPath(std::string_view relative_path) {
  while (!relative_path.empty()) {
    relative_path.remove_prefix(1);
    const std::string_view name =
        relative_path.substr(0, relative_path.find('/'));
    if (name.empty() || name == "." || name == "..") {
      return false;
    }
    relative_path.remove_prefix(name.size());
  }
  return true;
}

}  // namespace

std::vector<std::string> ListAndroidAssetDir(const char* path) {
  if (!IsAndroidAssetPath(path) || g_java_asset_manager.is_null()) {
    return {};
  }
  std::string_view relative_path(path + strlen(g_app_assets_dir));
  if (!IsCanonicalAssetPath(relative_path)) {
    return ListAndroidAssetDirUncached(path);
  }
  // Each listing is a JNI call. Walk down from the assets root with cached
  // listings and stop at the first name that isn't in the APK, e.g. for fonts
  // in `fonts.xml` that are loaded from `/system/fonts` instead.
  std::string dir(g_app_assets_dir);
  std::shared_ptr<const std::vector<std::string>> entries =
      GetAssetDirContents(dir);
  while (!relative_path.empty()) {
    relative_path.remove_prefix(1);
    const std::string_view name =
        relative_path.substr(0, relative_path.find('/'));
    if (std::find(entries->begin(), entries->end(), name) == entries->end()) {
      return {};
    }
    dir.append("/").append(name);
    entries = GetAssetDirContents(dir);
    relative_path.remove_prefix(name.size());
  }
  return *entries;
}

int GetAndroidAssetDirListCallsForTesting() {
  return g_asset_dir_list_calls.load();
}

// NOTE: While Cobalt now provides a mechanism for loading system fonts through
//       SbSystemGetPath(), using the fallback logic here is still preferred for
//       Android's fonts. The reason for this is that the Android OS actually
//       allows fonts to be loaded from two locations: one that it provides; and
//       one that the devices running its OS, which it calls vendors, can
//       provide. Rather than including the full Android font package, vendors
//       have the option of using a smaller Android font package and
//       supplementing it with their own fonts.
//
//       If Android were to use SbSystemGetPath() for its fonts, vendors would
//       have no way of providing those supplemental fonts to Cobalt, which
//       could result in a limited selection of fonts being available. By
//       treating Android's fonts as Cobalt's fonts, Cobalt can still offer a
//       straightforward mechanism for including vendor fonts via
//       SbSystemGetPath().
std::string FallbackPath(const std::string& path) {
  // We don't package most font files in Cobalt content and fallback to the
  // system font file of the same name.
  const std::string fonts_xml("fonts.xml");
  const std::string system_fonts_dir("/system/fonts/");
  const std::string cobalt_fonts_dir =
      std::string(g_app_assets_dir) + "/fonts/";

  // Fonts fallback to the system fonts.
  if (path.compare(0, cobalt_fonts_dir.length(), cobalt_fonts_dir) == 0) {
    std::string file_name = path.substr(cobalt_fonts_dir.length());
    // fonts.xml doesn't fallback.
    if (file_name != fonts_xml) {
      return system_fonts_dir + file_name;
    }
  }
  return std::string();
}

}  // namespace starboard
