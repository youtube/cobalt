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

#include "ui/gl/gl_context_egl.h"

#include <memory>
#include <utility>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "build/build_config.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/khronos/EGL/egl.h"
#include "third_party/khronos/EGL/eglext.h"
#include "ui/gl/gl_bindings.h"
#include "ui/gl/gl_display.h"
#include "ui/gl/gl_display_manager.h"
#include "ui/gl/gl_egl_api_implementation.h"
#include "ui/gl/gl_share_group.h"
#include "ui/gl/gl_surface_stub.h"
#include "ui/gl/init/gl_display_initializer.h"
#include "ui/gl/init/gl_factory.h"

#if BUILDFLAG(IS_OZONE)
#include "ui/ozone/public/ozone_platform.h"
#endif

namespace gl {

namespace {

// Minimal GLSurfaceStub exposing a test GLDisplayEGL and dummy EGLConfig so
// GLContextEGL::Initialize can be exercised without a real EGL surface.
// Ref-counted via GLSurface; holds a non-owning pointer to |display| (which
// must outlive the surface) and is intended for single-threaded test usage.
class FakeEGLSurface : public GLSurfaceStub {
 public:
  explicit FakeEGLSurface(GLDisplayEGL* display) : display_(display) {}

  GLDisplay* GetGLDisplay() override { return display_; }
  void* GetConfig() override { return reinterpret_cast<void*>(0x2); }

 protected:
  ~FakeEGLSurface() override = default;

 private:
  raw_ptr<GLDisplayEGL> display_;
};

// Test harness intercepting EGL driver calls to verify GLContextEGL version
// negotiation and fallback sequences without requiring a hardware GPU.
class GLContextEGLTest : public testing::Test {
 public:
  void SetUp() override {
    saved_egl_fns_ = g_driver_egl.fn;
    saved_gl_impl_ = GetGLImplementationParts();

    fake_extensions_ = "";
    fake_version_ = "1.5";
    max_supported_version_ = {3, 2};
    last_error_ = EGL_SUCCESS;
    config_renderable_type_ = EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT;
    create_context_attempts_.clear();
    saw_minor_version_attr_ = false;
    display_ = nullptr;

    g_driver_egl.fn.eglInitializeFn = &FakeInitialize;
    g_driver_egl.fn.eglTerminateFn = &FakeTerminate;
    g_driver_egl.fn.eglQueryStringFn = &FakeQueryString;
    g_driver_egl.fn.eglGetCurrentDisplayFn = &FakeGetCurrentDisplay;
    g_driver_egl.fn.eglGetDisplayFn = &FakeGetDisplay;
    g_driver_egl.fn.eglGetErrorFn = &FakeGetError;
    g_driver_egl.fn.eglGetProcAddressFn = &FakeGetProcAddress;
    g_driver_egl.fn.eglGetConfigAttribFn = &FakeGetConfigAttrib;
    g_driver_egl.fn.eglBindAPIFn = &FakeBindAPI;
    g_driver_egl.fn.eglCreateContextFn = &FakeCreateContext;
    g_driver_egl.fn.eglDestroyContextFn = &FakeDestroyContext;
    g_driver_egl.fn.eglGetCurrentContextFn = &FakeGetCurrentContext;
    g_driver_egl.fn.eglMakeCurrentFn = &FakeMakeCurrent;

    SetGLImplementation(kGLImplementationEGLANGLE);

#if BUILDFLAG(IS_OZONE)
    ui::OzonePlatform::InitParams params;
    params.single_process = true;
    ui::OzonePlatform::InitializeForGPU(params);
#endif
  }

  void TearDown() override {
    if (display_) {
      init::ShutdownGL(display_, false);
    }
    g_current_egl_context = nullptr;
    api_.reset();
    g_driver_egl.fn = saved_egl_fns_;
    SetGLImplementationParts(saved_gl_impl_);
  }

  void InitializeDisplay(const char* extensions) {
    fake_extensions_ = extensions;
    api_ = std::make_unique<RealEGLApi>();
    g_current_egl_context = api_.get();
    api_->Initialize(&g_driver_egl);
    display_ =
        GLDisplayManagerEGL::GetInstance()->GetDisplay(GpuPreference::kDefault);
    display_->SetDisplay(EGL_NO_DISPLAY);
    init::InitializeDisplay(display_, EGLDisplayPlatform(EGL_DEFAULT_DISPLAY));
  }

  static EGLBoolean GL_BINDING_CALL FakeInitialize(EGLDisplay display,
                                                   EGLint* major,
                                                   EGLint* minor) {
    if (major) {
      *major = 1;
    }
    if (minor) {
      *minor = 5;
    }
    return EGL_TRUE;
  }

  static EGLBoolean GL_BINDING_CALL FakeTerminate(EGLDisplay dpy) {
    return EGL_TRUE;
  }

  static const char* GL_BINDING_CALL FakeQueryString(EGLDisplay dpy,
                                                     EGLint name) {
    if (name == EGL_VERSION) {
      return fake_version_;
    }
    if (dpy == EGL_NO_DISPLAY) {
      return "";
    }
    return fake_extensions_;
  }

  static EGLDisplay GL_BINDING_CALL FakeGetCurrentDisplay() {
    return reinterpret_cast<EGLDisplay>(0x1);
  }

  static EGLDisplay GL_BINDING_CALL
  FakeGetDisplay(EGLNativeDisplayType native_display) {
    return reinterpret_cast<EGLDisplay>(0x1);
  }

  static EGLint GL_BINDING_CALL FakeGetError() { return last_error_; }

  static __eglMustCastToProperFunctionPointerType GL_BINDING_CALL
  FakeGetProcAddress(const char* procname) {
    return nullptr;
  }

  static EGLBoolean GL_BINDING_CALL FakeGetConfigAttrib(EGLDisplay dpy,
                                                        EGLConfig config,
                                                        EGLint attribute,
                                                        EGLint* value) {
    if (attribute == EGL_RENDERABLE_TYPE && value) {
      *value = config_renderable_type_;
      return EGL_TRUE;
    }
    return EGL_FALSE;
  }

  static EGLBoolean GL_BINDING_CALL FakeBindAPI(EGLenum api) {
    return EGL_TRUE;
  }

  static EGLContext GL_BINDING_CALL
  FakeCreateContext(EGLDisplay dpy,
                    EGLConfig config,
                    EGLContext share_context,
                    const EGLint* attrib_list) {
    EGLint major = 1;
    EGLint minor = 0;
    if (attrib_list) {
      for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
        if (attrib_list[i] == EGL_CONTEXT_MAJOR_VERSION) {
          major = attrib_list[i + 1];
        } else if (attrib_list[i] == EGL_CONTEXT_MINOR_VERSION) {
          minor = attrib_list[i + 1];
          saw_minor_version_attr_ = true;
        }
      }
    }
    create_context_attempts_.emplace_back(major, minor);
    if (std::make_pair(major, minor) <= max_supported_version_) {
      last_error_ = EGL_SUCCESS;
      return reinterpret_cast<EGLContext>(0x10);
    }
    last_error_ = EGL_BAD_MATCH;
    return EGL_NO_CONTEXT;
  }

  static EGLBoolean GL_BINDING_CALL FakeDestroyContext(EGLDisplay dpy,
                                                       EGLContext ctx) {
    return EGL_TRUE;
  }

  static EGLContext GL_BINDING_CALL FakeGetCurrentContext() {
    return EGL_NO_CONTEXT;
  }

  static EGLBoolean GL_BINDING_CALL FakeMakeCurrent(EGLDisplay dpy,
                                                    EGLSurface draw,
                                                    EGLSurface read,
                                                    EGLContext ctx) {
    return EGL_TRUE;
  }

 protected:
  static const char* fake_extensions_;
  static const char* fake_version_;
  static std::pair<EGLint, EGLint> max_supported_version_;
  static EGLint last_error_;
  static EGLint config_renderable_type_;
  static std::vector<std::pair<EGLint, EGLint>> create_context_attempts_;
  static bool saw_minor_version_attr_;

  ProcsEGL saved_egl_fns_;
  GLImplementationParts saved_gl_impl_{kGLImplementationNone};
  raw_ptr<GLDisplayEGL> display_ = nullptr;
  std::unique_ptr<RealEGLApi> api_;
};

const char* GLContextEGLTest::fake_extensions_ = "";
const char* GLContextEGLTest::fake_version_ = "1.5";
std::pair<EGLint, EGLint> GLContextEGLTest::max_supported_version_ = {3, 2};
EGLint GLContextEGLTest::last_error_ = EGL_SUCCESS;
EGLint GLContextEGLTest::config_renderable_type_ =
    EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT;
std::vector<std::pair<EGLint, EGLint>>
    GLContextEGLTest::create_context_attempts_;
bool GLContextEGLTest::saw_minor_version_attr_ = false;

// Verifies that when Cobalt launches on an ANGLE backend or native driver
// supporting OpenGL ES 3.2, GLContextEGL creates an ES 3.2 context on the
// first attempt without falling back.
TEST_F(GLContextEGLTest, CreatesEs32ContextWhenSupported) {
  InitializeDisplay("EGL_KHR_create_context EGL_KHR_no_config_context");
  max_supported_version_ = {3, 2};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 2)));
}

// Verifies that when Cobalt launches on ANGLE's OpenGL/GLES backend (which caps
// contexts at ES 3.1), requesting ES 3.2 falls back cleanly to ES 3.1.
TEST_F(GLContextEGLTest, FallsBackFromEs32ToEs31) {
  InitializeDisplay("EGL_KHR_create_context EGL_KHR_no_config_context");
  max_supported_version_ = {3, 1};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 2), std::make_pair(3, 1)));
}

// Verifies that on a device supporting at most OpenGL ES 3.0, Cobalt falls back
// through 3.2 -> 3.1 -> 3.0 instead of failing GPU initialization.
TEST_F(GLContextEGLTest, FallsBackFromEs32ToEs30) {
  InitializeDisplay("EGL_KHR_create_context EGL_KHR_no_config_context");
  max_supported_version_ = {3, 0};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 2), std::make_pair(3, 1),
                                   std::make_pair(3, 0)));
}

// Verifies that on an OpenGL ES 2.0-only device with EGL_KHR_no_config_context,
// Cobalt degrades cleanly from 3.2 -> 3.1 -> 3.0 -> 2.0.
TEST_F(GLContextEGLTest, FallsBackFromEs32ToEs20) {
  InitializeDisplay("EGL_KHR_create_context EGL_KHR_no_config_context");
  max_supported_version_ = {2, 0};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 2), std::make_pair(3, 1),
                                   std::make_pair(3, 0), std::make_pair(2, 0)));
}

// Verifies that on drivers with EGL_KHR_create_context and an ES 3-capable
// EGLConfig but without EGL_KHR_no_config_context, requesting ES 3.2 still
// falls back to the highest supported minor version (e.g. ES 3.1).
TEST_F(GLContextEGLTest, FallsBackWithoutNoConfigContextExtension) {
  InitializeDisplay("EGL_KHR_create_context");
  max_supported_version_ = {3, 1};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 2), std::make_pair(3, 1)));
}

// Verifies that on older EGL 1.4 drivers lacking EGL_KHR_create_context,
// requesting ES 3.2 clamps the minor version to 0 and passes only
// EGL_CONTEXT_CLIENT_VERSION without triggering a DCHECK or EGL error.
TEST_F(GLContextEGLTest, ClampsMinorVersionWithoutCreateContextExtension) {
  InitializeDisplay("");
  max_supported_version_ = {3, 0};

  auto share_group = base::MakeRefCounted<GLShareGroup>();
  auto surface = base::MakeRefCounted<FakeEGLSurface>(display_);
  auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

  GLContextAttribs attribs;
  attribs.client_major_es_version = 3;
  attribs.client_minor_es_version = 2;

  ASSERT_TRUE(context->Initialize(surface.get(), attribs));
  EXPECT_FALSE(saw_minor_version_attr_);
  EXPECT_THAT(create_context_attempts_,
              testing::ElementsAre(std::make_pair(3, 0)));
}

}  // namespace

}  // namespace gl
