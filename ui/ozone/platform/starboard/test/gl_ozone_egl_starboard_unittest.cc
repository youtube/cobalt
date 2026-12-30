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

#include "ui/ozone/platform/starboard/gl_ozone_egl_starboard.h"

#include <cstring>

#include "base/auto_reset.h"
#include "starboard/egl.h"
#include "starboard/extension/configuration.h"
#include "starboard/gles.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gl/gl_implementation.h"
#include "ui/ozone/platform/starboard/surface_factory_starboard.h"
#include "ui/ozone/public/gl_ozone.h"

namespace ui {

namespace {

SbEglBoolean FakeMakeCurrent(SbEglDisplay display,
                             SbEglSurface draw,
                             SbEglSurface read,
                             SbEglContext context) {
  return SB_EGL_TRUE;
}

void FakeEglExtensionProc() {}

// Only knows an extension entry point that isn't in the SbEglInterface.
SbEglCastsToProperFunctionPointerType FakeGetProcAddress(const char* name) {
  if (strcmp(name, "eglQueryDmaBufFormatsEXT") == 0) {
    return &FakeEglExtensionProc;
  }
  return nullptr;
}

void FakeGlClear(SbGlBitfield mask) {}

int FakeEglSwapInterval() {
  return 2;
}

// Holds fake EGL_NO_DISPLAY query results and call counts for Starboard ANGLE
// detection unit tests.
struct FakeClientQueryState {
  const char* extensions = nullptr;
  const char* version = nullptr;
  int version_query_count = 0;
  int get_error_count = 0;
};

FakeClientQueryState* g_fake_query_state = nullptr;

SbEglInt32 FakeGetError() {
  if (g_fake_query_state) {
    ++g_fake_query_state->get_error_count;
  }
  return SB_EGL_BAD_DISPLAY;
}

const char* FakeClientQueryString(SbEglDisplay display, SbEglInt32 name) {
  if (display != SB_EGL_NO_DISPLAY || !g_fake_query_state) {
    return nullptr;
  }
  if (name == SB_EGL_EXTENSIONS) {
    return g_fake_query_state->extensions;
  }
  if (name == SB_EGL_VERSION) {
    ++g_fake_query_state->version_query_count;
    return g_fake_query_state->version;
  }
  return nullptr;
}

}  // namespace

// Verifies that Starboard EGL client extension parsing matches the exact
// EGL_ANGLE_platform_angle token, and rejects null, empty, or prefix-only
// matches, so that Cobalt doesn't run ANGLE on top of a Starboard ANGLE.
TEST(GLOzoneEGLStarboardTest, DetectsAngleClientExtension) {
  EXPECT_FALSE(GLOzoneEGLStarboard::HasAnglePlatformExtension(nullptr));
  EXPECT_FALSE(GLOzoneEGLStarboard::HasAnglePlatformExtension(""));
  EXPECT_FALSE(GLOzoneEGLStarboard::HasAnglePlatformExtension(
      "EGL_EXT_client_extensions EGL_ANGLE_platform_angle_vulkan"));
  EXPECT_TRUE(GLOzoneEGLStarboard::HasAnglePlatformExtension(
      "EGL_ANGLE_platform_angle"));
  EXPECT_TRUE(GLOzoneEGLStarboard::HasAnglePlatformExtension(
      "EGL_EXT_client_extensions EGL_ANGLE_platform_angle EGL_KHR_debug"));
}

// Verifies that Starboard EGL client version parsing recognizes ANGLE version
// strings while rejecting Android 10+ META-EGL and non-ANGLE drivers.
TEST(GLOzoneEGLStarboardTest, DetectsAngleEglVersion) {
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion(nullptr));
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion(""));
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion("1.4"));
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion("1.5"));
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion("1.5 Android META-EGL"));
  EXPECT_FALSE(GLOzoneEGLStarboard::IsAngleEglVersion("1.5 TRIANGLE"));
  EXPECT_TRUE(GLOzoneEGLStarboard::IsAngleEglVersion(
      "1.5 (ANGLE 2.1.0 git hash: unknown hash)"));
  EXPECT_TRUE(GLOzoneEGLStarboard::IsAngleEglVersion("1.4 (ANGLE 2.1.0.0)"));
}

// Verifies that when Evergreen Cobalt initializes graphics on Android 10+
// devices (whose META-EGL loader advertises EGL_ANGLE_platform_angle alongside
// "1.5 Android META-EGL"), IsStarboardEglANGLE returns false so Cobalt loads
// its bundled ANGLE, while still returning true on a genuine Starboard ANGLE
// implementation and avoiding EGL_VERSION queries on legacy EGL 1.4 drivers.
TEST(GLOzoneEGLStarboardTest, DistinguishesAngleFromAndroidMetaEgl) {
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(nullptr));

  SbEglInterface egl = {};
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));

  egl.eglQueryString = &FakeClientQueryString;
  egl.eglGetError = &FakeGetError;
  FakeClientQueryState state;
  base::AutoReset<FakeClientQueryState*> scoped_state(&g_fake_query_state,
                                                      &state);

  // Android 10+ META-EGL advertises EGL_ANGLE_platform_angle without being
  // ANGLE itself.
  state.extensions =
      "EGL_EXT_client_extensions EGL_ANGLE_platform_angle EGL_KHR_debug";
  state.version = "1.5 Android META-EGL";
  state.version_query_count = 0;
  state.get_error_count = 0;
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));
  EXPECT_EQ(state.version_query_count, 1);
  EXPECT_EQ(state.get_error_count, 0);

  // Genuine Starboard ANGLE (e.g. desktop Linux modular builds).
  state.version = "1.5 (ANGLE 2.1.0 git hash: unknown hash)";
  state.version_query_count = 0;
  state.get_error_count = 0;
  EXPECT_TRUE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));
  EXPECT_EQ(state.version_query_count, 1);
  EXPECT_EQ(state.get_error_count, 0);

  // Legacy EGL 1.4 without EGL_ANGLE_platform_angle short-circuits before
  // querying EGL_VERSION on EGL_NO_DISPLAY.
  state.extensions = "EGL_EXT_client_extensions";
  state.version = nullptr;
  state.version_query_count = 0;
  state.get_error_count = 0;
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));
  EXPECT_EQ(state.version_query_count, 0);
  EXPECT_EQ(state.get_error_count, 0);

  // Legacy EGL 1.4 lacking EGL_EXT_client_extensions returns nullptr for
  // client extensions and drains EGL_BAD_DISPLAY via eglGetError().
  state.extensions = nullptr;
  state.version = nullptr;
  state.version_query_count = 0;
  state.get_error_count = 0;
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));
  EXPECT_EQ(state.version_query_count, 0);
  EXPECT_EQ(state.get_error_count, 1);

  // Driver advertising EGL_ANGLE_platform_angle but rejecting EGL_NO_DISPLAY
  // EGL_VERSION drains EGL_BAD_DISPLAY via eglGetError().
  state.extensions = "EGL_EXT_client_extensions EGL_ANGLE_platform_angle";
  state.version = nullptr;
  state.version_query_count = 0;
  state.get_error_count = 0;
  EXPECT_FALSE(GLOzoneEGLStarboard::IsStarboardEglANGLE(&egl));
  EXPECT_EQ(state.version_query_count, 1);
  EXPECT_EQ(state.get_error_count, 1);
}

// Verifies the Starboard EGL/GLES entry point lookup: SbEglInterface first,
// then eglGetProcAddress(), then SbGlesInterface, with missing interfaces and
// names handled safely.
TEST(GLOzoneEGLStarboardTest, ProcAddressFallbackOrder) {
  SbEglInterface egl = {};
  egl.eglMakeCurrent = &FakeMakeCurrent;
  egl.eglGetProcAddress = &FakeGetProcAddress;
  SbGlesInterface gles = {};
  gles.glClear = &FakeGlClear;

  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress("eglMakeCurrent",
                                                             &egl, &gles),
            reinterpret_cast<gl::GLFunctionPointerType>(&FakeMakeCurrent));
  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress(
                "eglQueryDmaBufFormatsEXT", &egl, &gles),
            reinterpret_cast<gl::GLFunctionPointerType>(&FakeEglExtensionProc));
  EXPECT_EQ(
      GLOzoneEGLStarboard::ResolveStarboardProcAddress("glClear", &egl, &gles),
      reinterpret_cast<gl::GLFunctionPointerType>(&FakeGlClear));
  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress("glUnknownProc",
                                                             &egl, &gles),
            nullptr);

  // Missing name or interfaces.
  EXPECT_EQ(
      GLOzoneEGLStarboard::ResolveStarboardProcAddress(nullptr, &egl, &gles),
      nullptr);
  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress("eglMakeCurrent",
                                                             nullptr, nullptr),
            nullptr);
  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress("glClear", nullptr,
                                                             &gles),
            reinterpret_cast<gl::GLFunctionPointerType>(&FakeGlClear));

  // An SbEglInterface without eglGetProcAddress.
  egl.eglGetProcAddress = nullptr;
  EXPECT_EQ(GLOzoneEGLStarboard::ResolveStarboardProcAddress(
                "eglQueryDmaBufFormatsEXT", &egl, &gles),
            nullptr);
}

// Verifies that GLOzoneEGLStarboard loads the static GL/EGL bindings with the
// platform's Starboard EGL implementation and resolves core EGL entry points.
TEST(GLOzoneEGLStarboardTest, InitializeStaticGLBindings) {
  const SbEglInterface* egl = SbGetEglInterface();
  if (!egl || !egl->eglGetProcAddress) {
    GTEST_SKIP() << "SbEglInterface unavailable in this test environment.";
  }

  const gl::GLImplementationParts implementation(gl::kGLImplementationEGLANGLE);
  SurfaceFactoryStarboard factory;
  GLOzone* gl_ozone = factory.GetGLOzone(implementation);
  ASSERT_NE(gl_ozone, nullptr);

  ASSERT_TRUE(gl_ozone->InitializeStaticGLBindings(implementation));
  EXPECT_NE(gl::GetGLProcAddress("eglGetError"), nullptr);

  gl_ozone->ShutdownGL(nullptr);
}

// Verifies that GetPlatformEglSwapInterval returns the platform's configured
// swap interval when available, and falls back to 1 when the Configuration
// extension or its callback is absent.
TEST(GLOzoneEGLStarboardTest, ReturnsPlatformEglSwapIntervalOrDefault) {
  // Missing extension (optional in Starboard).
  EXPECT_EQ(GetPlatformEglSwapInterval(nullptr), 1);

  // Partial extension table without the callback.
  CobaltExtensionConfigurationApi config = {};
  config.name = kCobaltExtensionConfigurationName;
  config.version = 1;
  EXPECT_EQ(GetPlatformEglSwapInterval(&config), 1);

  // Valid extension returns the configured (non-default) interval.
  config.CobaltEglSwapInterval = &FakeEglSwapInterval;
  EXPECT_EQ(GetPlatformEglSwapInterval(&config), 2);
}

}  // namespace ui
