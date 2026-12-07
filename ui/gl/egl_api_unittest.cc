// Copyright 2015 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>

#include "base/memory/raw_ptr.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gl/gl_display.h"
#include "ui/gl/gl_display_manager.h"
#include "ui/gl/gl_egl_api_implementation.h"
#include "ui/gl/gl_surface_egl.h"
#include "ui/gl/gl_switches.h"
#include "ui/gl/init/gl_display_initializer.h"
#include "ui/gl/init/gl_factory.h"

#if BUILDFLAG(IS_OZONE)
#include "ui/ozone/public/ozone_platform.h"
#endif

#if BUILDFLAG(IS_COBALT)
#include "base/memory/scoped_refptr.h"
#include "third_party/khronos/EGL/egl.h"
#include "third_party/khronos/EGL/eglext.h"
#include "ui/gl/gl_bindings.h"
#include "ui/gl/gl_context_egl.h"
#include "ui/gl/gl_share_group.h"
#include "ui/gl/gl_surface_stub.h"
#endif

namespace gl {

class EGLApiTest : public testing::Test {
 public:
  void SetUp() override {
    fake_client_extension_string_ = "";
    fake_extension_string_ = "";
    display_ = nullptr;

    g_driver_egl.fn.eglInitializeFn = &FakeInitialize;
    g_driver_egl.fn.eglTerminateFn = &FakeTerminate;
    g_driver_egl.fn.eglQueryStringFn = &FakeQueryString;
    g_driver_egl.fn.eglGetCurrentDisplayFn = &FakeGetCurrentDisplay;
    g_driver_egl.fn.eglGetDisplayFn = &FakeGetDisplay;
    g_driver_egl.fn.eglGetErrorFn = &FakeGetError;
    g_driver_egl.fn.eglGetProcAddressFn = &FakeGetProcAddress;

#if BUILDFLAG(IS_WIN)
    SetGLImplementation(kGLImplementationEGLANGLE);
#else
    SetGLImplementation(kGLImplementationEGLGLES2);
#endif

#if BUILDFLAG(IS_OZONE)
    ui::OzonePlatform::InitParams params;
    params.single_process = true;
    ui::OzonePlatform::InitializeForGPU(params);
#endif
  }

  void TearDown() override {
    init::ShutdownGL(display_, false);
    api_.reset(nullptr);

    fake_client_extension_string_ = "";
    fake_extension_string_ = "";
  }

  void InitializeAPI(const char* disabled_extensions) {
    api_ = std::make_unique<RealEGLApi>();
    g_current_egl_context = api_.get();
    api_->Initialize(&g_driver_egl);
    if (disabled_extensions) {
      SetDisabledExtensionsEGL(disabled_extensions);
    }
    display_ =
        GLDisplayManagerEGL::GetInstance()->GetDisplay(GpuPreference::kDefault);
    // Clear the display so InitializeDisplay() will re-initialize it.
    display_->SetDisplay(EGL_NO_DISPLAY);
    init::InitializeDisplay(display_, EGLDisplayPlatform(EGL_DEFAULT_DISPLAY));
  }

  void SetFakeExtensionString(const char* fake_string,
                              const char* fake_client_string) {
    fake_extension_string_ = fake_string;
    fake_client_extension_string_ = fake_client_string;
  }

  static EGLBoolean GL_BINDING_CALL FakeInitialize(EGLDisplay display,
                                                   EGLint * major,
                                                   EGLint * minor) {
    return EGL_TRUE;
  }

  static EGLBoolean GL_BINDING_CALL FakeTerminate(EGLDisplay dpy) {
    return EGL_TRUE;
  }

  static const char* GL_BINDING_CALL FakeQueryString(EGLDisplay dpy,
                                                     EGLint name) {
    if (dpy == EGL_NO_DISPLAY) {
      return fake_client_extension_string_;
    } else {
      return fake_extension_string_;
    }
  }

  static EGLDisplay GL_BINDING_CALL FakeGetCurrentDisplay() {
    return reinterpret_cast<EGLDisplay>(0x1);
  }

  static EGLDisplay GL_BINDING_CALL FakeGetDisplay(
      EGLNativeDisplayType native_display) {
    return reinterpret_cast<EGLDisplay>(0x1);
  }

  static EGLint GL_BINDING_CALL FakeGetError() {
    return EGL_SUCCESS;
  }

  static __eglMustCastToProperFunctionPointerType GL_BINDING_CALL
  FakeGetProcAddress(const char* procname) {
    return nullptr;
  }

  std::pair<const char*, const char*> GetExtensions() {
    return std::make_pair(
        api_->eglQueryStringFn(EGL_NO_DISPLAY, EGL_EXTENSIONS),
        api_->eglQueryStringFn(api_->eglGetCurrentDisplayFn(), EGL_EXTENSIONS));
  }

 protected:
  static const char* fake_extension_string_;
  static const char* fake_client_extension_string_;

  raw_ptr<GLDisplayEGL> display_ = nullptr;
  std::unique_ptr<RealEGLApi> api_;
};

const char* EGLApiTest::fake_extension_string_ = "";
const char* EGLApiTest::fake_client_extension_string_ = "";

TEST_F(EGLApiTest, DisabledExtensionBitTest) {
  static const char* kFakeExtensions = "EGL_KHR_fence_sync";
  static const char* kFakeClientExtensions = "";
  static const char* kFakeDisabledExtensions = "EGL_KHR_fence_sync";

  SetFakeExtensionString(kFakeExtensions, kFakeClientExtensions);
  InitializeAPI(nullptr);

  EXPECT_TRUE(this->display_->ext->b_EGL_KHR_fence_sync);

  InitializeAPI(kFakeDisabledExtensions);

  EXPECT_FALSE(this->display_->ext->b_EGL_KHR_fence_sync);
}

TEST_F(EGLApiTest, DisabledExtensionStringTest) {
  static const char* kFakeExtensions =
      "EGL_EXT_1 EGL_KHR_fence_sync EGL_EXT_3 EGL_KHR_wait_sync";
  static const char* kFakeClientExtensions =
      "EGL_CLIENT_EXT_1 EGL_CLIENT_EXT_2";
  static const char* kFakeDisabledExtensions =
      "EGL_KHR_fence_sync,EGL_KHR_wait_sync";
  static const char* kFilteredExtensions = "EGL_EXT_1 EGL_EXT_3";
  static const char* kFilteredClientExtensions =
      "EGL_CLIENT_EXT_1 EGL_CLIENT_EXT_2";

  SetFakeExtensionString(kFakeExtensions, kFakeClientExtensions);
  InitializeAPI(nullptr);

  EXPECT_STREQ(kFakeClientExtensions, GetExtensions().first);
  EXPECT_STREQ(kFakeExtensions, GetExtensions().second);

  InitializeAPI(kFakeDisabledExtensions);

  EXPECT_STREQ(kFilteredClientExtensions, GetExtensions().first);
  EXPECT_STREQ(kFilteredExtensions, GetExtensions().second);
}

#if BUILDFLAG(IS_COBALT)
namespace {

// Minimal GLSurfaceStub exposing a test GLDisplayEGL and dummy EGLConfig.
class FakeNoErrorEGLSurface : public GLSurfaceStub {
 public:
  explicit FakeNoErrorEGLSurface(GLDisplayEGL* display) : display_(display) {}

  GLDisplay* GetGLDisplay() override { return display_; }
  void* GetConfig() override { return reinterpret_cast<void*>(0x2); }

 protected:
  ~FakeNoErrorEGLSurface() override = default;

 private:
  raw_ptr<GLDisplayEGL> display_;
};

// Test harness intercepting EGL driver calls to verify GLContextEGL's
// EGL_KHR_create_context_no_error gating.
class EGLContextNoErrorTest : public testing::Test {
 public:
  void SetUp() override {
    saved_egl_fns_ = g_driver_egl.fn;
    saved_gl_impl_ = GetGLImplementationParts();

    fake_version_ = "1.5";
    fake_extensions_ = "";
    saw_no_error_attr_ = false;
    extensions_query_count_ = 0;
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
    init::ShutdownGL(display_, false);
    g_current_egl_context = nullptr;
    api_.reset();
    g_driver_egl.fn = saved_egl_fns_;
    SetGLImplementationParts(saved_gl_impl_);
  }

  bool InitializeContext(const char* version,
                         const char* extensions,
                         bool can_skip_validation = true) {
    fake_version_ = version;
    fake_extensions_ = extensions;
    saw_no_error_attr_ = false;
    extensions_query_count_ = 0;

    g_current_egl_context = nullptr;
    api_ = std::make_unique<RealEGLApi>();
    g_current_egl_context = api_.get();
    api_->Initialize(&g_driver_egl);
    display_ =
        GLDisplayManagerEGL::GetInstance()->GetDisplay(GpuPreference::kDefault);
    display_->SetDisplay(EGL_NO_DISPLAY);
    init::InitializeDisplay(display_, EGLDisplayPlatform(EGL_DEFAULT_DISPLAY));
    // Clear RealEGLApi's per-display extension cache before creating any
    // GLContext (TotalGLContexts() == 0) so extensions_query_count_ tracks
    // GLContextEGL::InitializeImpl's own eglQueryString(..., EGL_EXTENSIONS).
    api_->SetDisabledExtensions("");
    extensions_query_count_ = 0;

    auto share_group = base::MakeRefCounted<GLShareGroup>();
    auto surface = base::MakeRefCounted<FakeNoErrorEGLSurface>(display_);
    auto context = base::MakeRefCounted<GLContextEGL>(share_group.get());

    GLContextAttribs attribs;
    attribs.can_skip_validation = can_skip_validation;
    attribs.client_major_es_version = 3;
    attribs.client_minor_es_version = 0;
    return context->Initialize(surface.get(), attribs);
  }

  static EGLBoolean GL_BINDING_CALL FakeInitialize(EGLDisplay display,
                                                   EGLint* major,
                                                   EGLint* minor) {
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
    if (name == EGL_EXTENSIONS) {
      ++extensions_query_count_;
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
  static EGLint GL_BINDING_CALL FakeGetError() { return EGL_SUCCESS; }
  static __eglMustCastToProperFunctionPointerType GL_BINDING_CALL
  FakeGetProcAddress(const char* procname) {
    return nullptr;
  }
  static EGLBoolean GL_BINDING_CALL FakeGetConfigAttrib(EGLDisplay dpy,
                                                        EGLConfig config,
                                                        EGLint attribute,
                                                        EGLint* value) {
    if (attribute == EGL_RENDERABLE_TYPE && value) {
      *value = EGL_OPENGL_ES2_BIT | EGL_OPENGL_ES3_BIT;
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
    if (attrib_list) {
      for (int i = 0; attrib_list[i] != EGL_NONE; i += 2) {
        if (attrib_list[i] == EGL_CONTEXT_OPENGL_NO_ERROR_KHR &&
            attrib_list[i + 1] == EGL_TRUE) {
          saw_no_error_attr_ = true;
        }
      }
    }
    return reinterpret_cast<EGLContext>(0x10);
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
  static const char* fake_version_;
  static const char* fake_extensions_;
  static bool saw_no_error_attr_;
  static int extensions_query_count_;

  ProcsEGL saved_egl_fns_;
  GLImplementationParts saved_gl_impl_{kGLImplementationNone};
  raw_ptr<GLDisplayEGL> display_ = nullptr;
  std::unique_ptr<RealEGLApi> api_;
};

const char* EGLContextNoErrorTest::fake_version_ = "1.5";
const char* EGLContextNoErrorTest::fake_extensions_ = "";
bool EGLContextNoErrorTest::saw_no_error_attr_ = false;
int EGLContextNoErrorTest::extensions_query_count_ = 0;

// Verifies that when Cobalt creates a validation-free GL context on ANGLE
// (whose EGL_VERSION includes a vendor suffix with extra dots, e.g.
// "1.5 (ANGLE 2.1.0 ...)"), EGL_CONTEXT_OPENGL_NO_ERROR_KHR is enabled when
// EGL_KHR_create_context_no_error is advertised.
TEST_F(EGLContextNoErrorTest, EnablesNoErrorForAngleVersionString) {
  ASSERT_TRUE(InitializeContext(
      "1.5 (ANGLE 2.1.0 git hash: unknown hash)",
      "EGL_KHR_create_context EGL_KHR_create_context_no_error"));
  EXPECT_TRUE(saw_no_error_attr_);
  EXPECT_EQ(extensions_query_count_, 1);
}

// Verifies that on EGL 1.5 displays that do not advertise
// EGL_KHR_create_context_no_error (such as Android META-EGL), Cobalt omits
// EGL_CONTEXT_OPENGL_NO_ERROR_KHR to avoid EGL_BAD_ATTRIBUTE failures.
TEST_F(EGLContextNoErrorTest, OmitsNoErrorForMetaEglWithoutExtension) {
  ASSERT_TRUE(
      InitializeContext("1.5 Android META-EGL", "EGL_KHR_create_context"));
  EXPECT_FALSE(saw_no_error_attr_);
}

// Verifies that on ANGLE displays with forced validation (where
// EGL_KHR_create_context_no_error is not advertised), Cobalt omits
// EGL_CONTEXT_OPENGL_NO_ERROR_KHR.
TEST_F(EGLContextNoErrorTest, OmitsNoErrorForAngleWithoutExtension) {
  ASSERT_TRUE(InitializeContext("1.5 (ANGLE 2.1.0 git hash: unknown hash)",
                                "EGL_KHR_create_context"));
  EXPECT_FALSE(saw_no_error_attr_);
}

// Verifies that EGL 1.4 drivers advertising EGL_KHR_create_context_no_error
// (an EGL 1.4 extension) receive EGL_CONTEXT_OPENGL_NO_ERROR_KHR.
TEST_F(EGLContextNoErrorTest, EnablesNoErrorOnEgl14WithExtension) {
  ASSERT_TRUE(InitializeContext(
      "1.4", "EGL_KHR_create_context EGL_KHR_create_context_no_error"));
  EXPECT_TRUE(saw_no_error_attr_);
}

// Verifies that when validation skipping is not requested (e.g. WebGL or
// debug contexts), GLContextEGL avoids querying EGL_EXTENSIONS or passing
// EGL_CONTEXT_OPENGL_NO_ERROR_KHR.
TEST_F(EGLContextNoErrorTest, SkipsNoErrorChecksWhenValidationEnabled) {
  ASSERT_TRUE(InitializeContext(
      "1.5 (ANGLE 2.1.0 git hash: unknown hash)",
      "EGL_KHR_create_context EGL_KHR_create_context_no_error",
      /*can_skip_validation=*/false));
  EXPECT_FALSE(saw_no_error_attr_);
  EXPECT_EQ(extensions_query_count_, 0);
}

}  // namespace
#endif  // BUILDFLAG(IS_COBALT)

}  // namespace gl
