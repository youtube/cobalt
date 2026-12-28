// Copyright 2024 The Cobalt Authors. All Rights Reserved.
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
#include <memory>
#include <string_view>

#include "base/compiler_specific.h"
#include "base/strings/string_split.h"
#include "starboard/egl.h"
#include "starboard/extension/configuration.h"
#include "starboard/gles.h"
#include "starboard/system.h"
#include "ui/ozone/common/egl_util.h"

#if BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
// Implemented by ANGLE's EGL back-end (FunctionsEGLDL.cpp).
extern "C" void ANGLESetNativeEGLGetProcAddress(
    void* (*get_proc_address)(const char* name));
#endif  // BUILDFLAG(IS_COBALT_HERMETIC_BUILD)

namespace ui {

namespace {

// The EGL swap interval of a platform that does not configure one: one frame
// per display refresh.
constexpr int kDefaultEglSwapInterval = 1;

// Returns the platform's CobaltEglSwapInterval(), or the default if the
// platform does not provide one.
int GetPlatformEglSwapInterval() {
  const auto* configuration =
      static_cast<const CobaltExtensionConfigurationApi*>(
          SbSystemGetExtension(kCobaltExtensionConfigurationName));
  return ui::GetPlatformEglSwapInterval(configuration);
}

// The window surface on Starboard platforms. It exists to swap at the
// platform's CobaltEglSwapInterval() while vsync is enabled, as Cobalt 25 did.
// It is ref-counted and created by GLOzoneEGLStarboard::CreateViewGLSurface(),
// whose caller owns it. Like its base class, it is used only on the thread
// where its GL context is current.
class GLSurfaceEGLStarboard : public gl::NativeViewGLSurfaceEGL {
 public:
  using gl::NativeViewGLSurfaceEGL::NativeViewGLSurfaceEGL;

 protected:
  int GetVSyncEnabledSwapInterval() const override {
    static const int swap_interval = GetPlatformEglSwapInterval();
    return swap_interval;
  }

 private:
  ~GLSurfaceEGLStarboard() override = default;
};

}  // namespace

// CFI checks are disabled because this calls a function pointer provided by
// the Starboard library, which cannot be verified across the DSO boundary.
NO_SANITIZE("cfi-icall")
int GetPlatformEglSwapInterval(
    const CobaltExtensionConfigurationApi* configuration) {
  if (configuration &&
      strcmp(configuration->name, kCobaltExtensionConfigurationName) == 0 &&
      configuration->version >= 1 && configuration->CobaltEglSwapInterval) {
    return configuration->CobaltEglSwapInterval();
  }
  return kDefaultEglSwapInterval;
}

// Macro to simplify the lookup of function pointers from a given interface.
// It checks if 'name' matches '#func_name' and returns the corresponding
// function pointer from 'interface_ptr'.
#define GET_INTERFACE_PROC_ADDRESS_ENTRY(func_name, interface_ptr) \
  if (strcmp(name, #func_name) == 0) {                             \
    return reinterpret_cast<gl::GLFunctionPointerType>(            \
        interface_ptr->func_name);                                 \
  }

// Helper function to look up EGL function pointers from the SbEglInterface.
gl::GLFunctionPointerType GetEglInterfaceProcAddress(
    const char* name,
    const SbEglInterface* egl) {
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglChooseConfig, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCopyBuffers, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreateContext, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreatePbufferSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreatePixmapSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreateWindowSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglDestroyContext, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglDestroySurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetConfigAttrib, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetConfigs, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetCurrentDisplay, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetCurrentSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetDisplay, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetError, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetProcAddress, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglInitialize, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglMakeCurrent, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglQueryContext, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglQueryString, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglQuerySurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglSwapBuffers, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglTerminate, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglWaitGL, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglWaitNative, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglBindTexImage, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglReleaseTexImage, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglSurfaceAttrib, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglSwapInterval, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglBindAPI, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglQueryAPI, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreatePbufferFromClientBuffer, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglReleaseThread, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglWaitClient, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetCurrentContext, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreateSync, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglDestroySync, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglClientWaitSync, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetSyncAttrib, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreateImage, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglDestroyImage, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglGetPlatformDisplay, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreatePlatformWindowSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglCreatePlatformPixmapSurface, egl);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(eglWaitSync, egl);
  return nullptr;
}

// Helper function to look up GLES2 function pointers from the SbGlesInterface.
gl::GLFunctionPointerType GetGlesInterfaceProcAddress(
    const char* name,
    const SbGlesInterface* gles) {
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glActiveTexture, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glAttachShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBindAttribLocation, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBindBuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBindFramebuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBindRenderbuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBindTexture, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBlendColor, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBlendEquation, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBlendEquationSeparate, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBlendFunc, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBlendFuncSeparate, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBufferData, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glBufferSubData, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCheckFramebufferStatus, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glClear, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glClearColor, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glClearDepthf, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glClearStencil, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glColorMask, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCompileShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCompressedTexImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCompressedTexSubImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCopyTexImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCopyTexSubImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCreateProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCreateShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glCullFace, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteBuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteFramebuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteRenderbuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDeleteTextures, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDepthFunc, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDepthMask, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDepthRangef, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDetachShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDisable, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDisableVertexAttribArray, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDrawArrays, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glDrawElements, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glEnable, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glEnableVertexAttribArray, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glFinish, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glFlush, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glFramebufferRenderbuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glFramebufferTexture2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glFrontFace, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGenBuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGenerateMipmap, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGenFramebuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGenRenderbuffers, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGenTextures, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetActiveAttrib, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetActiveUniform, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetAttachedShaders, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetAttribLocation, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetBooleanv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetBufferParameteriv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetError, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetFloatv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetFramebufferAttachmentParameteriv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetIntegerv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetProgramiv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetProgramInfoLog, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetRenderbufferParameteriv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetShaderiv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetShaderInfoLog, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetShaderPrecisionFormat, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetShaderSource, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetString, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetTexParameterfv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetTexParameteriv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetUniformfv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetUniformiv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetUniformLocation, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetVertexAttribfv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetVertexAttribiv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glGetVertexAttribPointerv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glHint, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsBuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsEnabled, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsFramebuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsRenderbuffer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsShader, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glIsTexture, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glLineWidth, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glLinkProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glPixelStorei, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glPolygonOffset, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glReadPixels, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glReleaseShaderCompiler, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glRenderbufferStorage, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glSampleCoverage, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glScissor, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glShaderBinary, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glShaderSource, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilFunc, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilFuncSeparate, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilMask, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilMaskSeparate, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilOp, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glStencilOpSeparate, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexParameterf, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexParameterfv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexParameteri, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexParameteriv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glTexSubImage2D, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform1f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform1fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform1i, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform1iv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform2f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform2fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform2i, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform2iv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform3f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform3fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform3i, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform3iv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform4f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform4fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform4i, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniform4iv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniformMatrix2fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniformMatrix3fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUniformMatrix4fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glUseProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glValidateProgram, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib1f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib1fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib2f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib2fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib3f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib3fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib4f, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttrib4fv, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glVertexAttribPointer, gles);
  GET_INTERFACE_PROC_ADDRESS_ENTRY(glViewport, gles);
  return nullptr;
}

// static
bool GLOzoneEGLStarboard::HasAnglePlatformExtension(const char* extensions) {
  if (!extensions) {
    return false;
  }
  constexpr std::string_view kExtension = "EGL_ANGLE_platform_angle";
  for (std::string_view extension : base::SplitStringPiece(
           extensions, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (extension == kExtension) {
      return true;
    }
  }
  return false;
}

// static
bool GLOzoneEGLStarboard::IsAngleEglVersion(const char* version) {
  if (!version) {
    return false;
  }
  return std::string_view(version).find("(ANGLE ") != std::string_view::npos;
}

// static
gl::GLFunctionPointerType GLOzoneEGLStarboard::ResolveStarboardProcAddress(
    const char* name,
    const SbEglInterface* egl,
    const SbGlesInterface* gles) {
  if (!name) {
    return nullptr;
  }
  gl::GLFunctionPointerType proc =
      egl ? GetEglInterfaceProcAddress(name, egl) : nullptr;
  if (!proc && egl && egl->eglGetProcAddress) {
    proc = reinterpret_cast<gl::GLFunctionPointerType>(
        egl->eglGetProcAddress(name));
  }
  if (!proc && gles) {
    proc = GetGlesInterfaceProcAddress(name, gles);
  }
  return proc;
}

// static
gl::GLFunctionPointerType GLOzoneEGLStarboard::GetStarboardProcAddress(
    const char* name) {
  return ResolveStarboardProcAddress(name, SbGetEglInterface(),
                                     SbGetGlesInterface());
}

// static
void* GLOzoneEGLStarboard::GetStarboardProcAddressForANGLE(const char* name) {
  return reinterpret_cast<void*>(GetStarboardProcAddress(name));
}

// static
bool GLOzoneEGLStarboard::IsStarboardEglANGLE() {
  return IsStarboardEglANGLE(SbGetEglInterface());
}

// static
bool GLOzoneEGLStarboard::IsStarboardEglANGLE(const SbEglInterface* egl) {
  if (!egl || !egl->eglQueryString) {
    return false;
  }
  const char* client_extensions =
      egl->eglQueryString(SB_EGL_NO_DISPLAY, SB_EGL_EXTENSIONS);
  if (!HasAnglePlatformExtension(client_extensions)) {
    // Drain any EGL_BAD_DISPLAY left by a legacy EGL 1.4 driver that does not
    // support querying client extensions on EGL_NO_DISPLAY.
    if (!client_extensions && egl->eglGetError) {
      egl->eglGetError();
    }
    return false;
  }
  // Note: querying EGL_NO_DISPLAY inspects the loader's version string (e.g.
  // "1.5 Android META-EGL" vs "1.5 (ANGLE ...)"), so it distinguishes Android
  // META-EGL from direct Starboard ANGLE but cannot detect ANGLE loaded behind
  // Android's system META-EGL driver.
  const char* version = egl->eglQueryString(SB_EGL_NO_DISPLAY, SB_EGL_VERSION);
  if (!version) {
    // Drain any EGL_BAD_DISPLAY left by an EGL 1.4 driver that advertises
    // EGL_ANGLE_platform_angle without supporting EGL_NO_DISPLAY EGL_VERSION.
    if (egl->eglGetError) {
      egl->eglGetError();
    }
    return false;
  }
  return IsAngleEglVersion(version);
}

GLOzoneEGLStarboard::GLOzoneEGLStarboard() = default;

GLOzoneEGLStarboard::~GLOzoneEGLStarboard() = default;

scoped_refptr<gl::GLSurface> GLOzoneEGLStarboard::CreateViewGLSurface(
    gl::GLDisplay* display,
    gfx::AcceleratedWidget window) {
  CHECK(window != gfx::kNullAcceleratedWidget);
  // TODO(b/371272304): Verify widget dimensions match our expected display size
  // (likely full screen for Cobalt).
  return gl::InitializeGLSurface(new GLSurfaceEGLStarboard(
      display->GetAs<gl::GLDisplayEGL>(), window, nullptr));
}

scoped_refptr<gl::GLSurface> GLOzoneEGLStarboard::CreateOffscreenGLSurface(
    gl::GLDisplay* display,
    const gfx::Size& size) {
  gl::GLDisplayEGL* egl_display = display->GetAs<gl::GLDisplayEGL>();
  // For zero-sized default offscreen surfaces, prefer SurfacelessEGL when
  // supported by the EGL driver. Surfaceless contexts pass EGL_NO_SURFACE,
  // avoiding allocating an unnecessary dummy pbuffer in GPU memory.
  if (egl_display->IsEGLSurfacelessContextSupported() && size.IsZero()) {
    return gl::InitializeGLSurface(new gl::SurfacelessEGL(egl_display, size));
  } else {
    return gl::InitializeGLSurface(new gl::PbufferGLSurfaceEGL(
        egl_display, size.IsZero() ? gfx::Size(1, 1) : size));
  }
}

gl::EGLDisplayPlatform GLOzoneEGLStarboard::GetNativeDisplay() {
  CreateDisplayTypeIfNeeded();
  return gl::EGLDisplayPlatform(
      reinterpret_cast<EGLNativeDisplayType>(display_type_));
}

bool GLOzoneEGLStarboard::LoadGLES2Bindings(
    const gl::GLImplementationParts& implementation) {
  DCHECK_EQ(implementation.gl, gl::kGLImplementationEGLANGLE)
      << "Not supported: " << implementation.ToString();
  const SbEglInterface* egl = SbGetEglInterface();
  if (!egl || !egl->eglGetProcAddress) {
    LOG(ERROR) << "GLOzoneEGLStarboard::LoadGLES2Bindings missing "
                  "SbEglInterface";
    return false;
  }
#if BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
  if (IsStarboardEglANGLE()) {
    // Starboard's EGL is ANGLE already, so bind to it directly rather than
    // running Cobalt's ANGLE on top of it.
    gl::SetGLGetProcAddressProc(&GetStarboardProcAddress);
    return true;
  }
  // Load EGL and GLES through Cobalt's ANGLE, which runs on top of the native
  // driver. ANGLE can't dlopen() the platform's EGL library in hermetic builds,
  // so give it the native EGL and GLES entry points from Starboard.
  ANGLESetNativeEGLGetProcAddress(&GetStarboardProcAddressForANGLE);
  return LoadDefaultEGLGLES2Bindings(implementation);
#else
  // In non-hermetic builds Cobalt and Starboard share one ANGLE, which is
  // already Starboard's EGL/GLES implementation, so bind to it directly.
  gl::GLGetProcAddressProc gl_proc =
      reinterpret_cast<gl::GLGetProcAddressProc>(egl->eglGetProcAddress);

  gl::SetGLGetProcAddressProc(gl_proc);
  return true;
#endif  // BUILDFLAG(IS_COBALT_HERMETIC_BUILD)
}

void GLOzoneEGLStarboard::CreateDisplayTypeIfNeeded() {
  if (!have_display_type_) {
    display_type_ = reinterpret_cast<void*>(SB_EGL_DEFAULT_DISPLAY);
    have_display_type_ = true;
  }
}

}  // namespace ui
