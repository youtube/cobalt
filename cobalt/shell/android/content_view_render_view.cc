// Copyright 2012 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "cobalt/shell/android/content_view_render_view.h"

#include <android/bitmap.h>

#include <memory>

#include "base/android/build_info.h"
#include "base/android/jni_android.h"
#include "base/android/jni_string.h"
#include "base/android/scoped_java_ref.h"
#include "base/functional/bind.h"
#include "base/lazy_instance.h"
#include "cc/slim/layer.h"
#include "cobalt/common/ui_plane_visibility_android.h"
#include "cobalt/shell/android/cobalt_shell_jni_headers/ContentViewRenderView_jni.h"
#include "content/public/browser/android/compositor.h"
#include "content/public/browser/web_contents.h"
#include "gpu/config/gpu_finch_features.h"
#include "ui/android/view_android.h"
#include "ui/android/window_android.h"
#include "ui/gfx/android/android_surface_control_compat.h"
#include "ui/gfx/android/java_bitmap.h"
#include "ui/gfx/geometry/size.h"

using base::android::JavaParamRef;
using base::android::ScopedJavaLocalRef;

namespace cobalt {

ContentViewRenderView::ContentViewRenderView(JNIEnv* env,
                                             jobject obj,
                                             gfx::NativeWindow root_window)
    : root_window_(root_window), current_surface_format_(0) {
  java_obj_.Reset(env, obj);
}

ContentViewRenderView::~ContentViewRenderView() {}

// static
static jlong JNI_ContentViewRenderView_Init(
    JNIEnv* env,
    const JavaParamRef<jobject>& obj,
    const JavaParamRef<jobject>& jroot_window_android) {
  gfx::NativeWindow root_window =
      ui::WindowAndroid::FromJavaWindowAndroid(jroot_window_android);
  ContentViewRenderView* content_view_render_view =
      new ContentViewRenderView(env, obj, root_window);
  return reinterpret_cast<intptr_t>(content_view_render_view);
}

// static
// Whether Java should create the window SurfaceControl (Android 14+). When
// passed to SurfaceChanged(), CompositorImpl::SetSurface() uses it instead of
// the window surface.
static jboolean JNI_ContentViewRenderView_ShouldUseWindowSurfaceControl(
    JNIEnv* env) {
  return features::IsAndroidSurfaceControlEnabled() &&
         gfx::SurfaceControl::SupportsSurfacelessControl();
}

// static
static jboolean JNI_ContentViewRenderView_IsHideUiPlaneInEglModeEnabled(
    JNIEnv* env) {
  return features::IsCobaltHideUiPlaneInEglModeEnabled();
}

void ContentViewRenderView::Destroy(JNIEnv* env,
                                    const JavaParamRef<jobject>& obj) {
  SetUiPlaneHiddenRequested(false);
  delete this;
}

void ContentViewRenderView::SetCurrentWebContents(
    JNIEnv* env,
    const JavaParamRef<jobject>& obj,
    const JavaParamRef<jobject>& jweb_contents) {
  InitCompositor();
  content::WebContents* web_contents =
      content::WebContents::FromJavaWebContents(jweb_contents);
  compositor_->SetRootLayer(web_contents
                                ? web_contents->GetNativeView()->GetLayer()
                                : scoped_refptr<cc::slim::Layer>());
}

void ContentViewRenderView::OnPhysicalBackingSizeChanged(
    JNIEnv* env,
    const JavaParamRef<jobject>& obj,
    const JavaParamRef<jobject>& jweb_contents,
    jint width,
    jint height) {
  content::WebContents* web_contents =
      content::WebContents::FromJavaWebContents(jweb_contents);
  gfx::Size size(width, height);
  web_contents->GetNativeView()->OnPhysicalBackingSizeChanged(size);
}

void ContentViewRenderView::SurfaceCreated(JNIEnv* env,
                                           const JavaParamRef<jobject>& obj) {
  current_surface_format_ = 0;
  ui_plane_hidden_ = false;
  SetUiPlaneHiddenRequested(false);
  InitCompositor();
}

void ContentViewRenderView::SurfaceDestroyed(JNIEnv* env,
                                             const JavaParamRef<jobject>& obj) {
  ui_plane_hidden_ = false;
  SetUiPlaneHiddenRequested(false);
  // When we switch from Chrome to other app we can't detach child surface
  // controls because it leads to a visible hole: b/157439199. To avoid this we
  // don't detach surfaces if the surface is going to be destroyed, they will be
  // detached and freed by OS.
  compositor_->PreserveChildSurfaceControls();

  compositor_->SetSurface(nullptr, false, nullptr);
  compositor_->SetWindowSurfaceControl(nullptr);
  current_surface_format_ = 0;
}

void ContentViewRenderView::SurfaceChanged(
    JNIEnv* env,
    const JavaParamRef<jobject>& obj,
    jint format,
    jint width,
    jint height,
    const JavaParamRef<jobject>& surface,
    const JavaParamRef<jobject>& surface_control,
    const JavaParamRef<jobject>& host_input_token) {
  if (current_surface_format_ != format) {
    current_surface_format_ = format;
    // Non-null only on Android 14+ (see ShouldUseWindowSurfaceControl()).
    compositor_->SetWindowSurfaceControl(surface_control);
    const int sdk_int = base::android::BuildInfo::GetInstance()->sdk_int();
    // Whether |surface| itself can be used to create SurfaceControls
    // (createFromWindow()): true only on Android 10-11. Android 14+ uses
    // |surface_control| instead, and SetSurface() ignores this flag then.
    const bool can_be_used_with_surface_control =
        base::android::SDK_VERSION_Q <= sdk_int &&
        sdk_int <= base::android::SDK_VERSION_R;
    compositor_->SetSurface(surface, can_be_used_with_surface_control,
                            host_input_token);
  }
  compositor_->SetWindowBounds(gfx::Size(width, height));
}

void ContentViewRenderView::SetOverlayVideoMode(
    JNIEnv* env,
    const JavaParamRef<jobject>& obj,
    bool enabled) {
  compositor_->SetRequiresAlphaChannel(enabled);
  compositor_->SetBackgroundColor(enabled ? SK_ColorTRANSPARENT
                                          : SK_ColorWHITE);
  compositor_->SetNeedsComposite();
}

void ContentViewRenderView::UpdateLayerTreeHost() {
  // TODO(wkorman): Rename Layout to UpdateLayerTreeHost in all Android
  // Compositor related classes.
}

void ContentViewRenderView::DidSwapBuffers(const gfx::Size& swap_size) {
  if (!features::IsCobaltHideUiPlaneInEglModeEnabled() ||
      current_surface_format_ == 0) {
    return;
  }
  const bool hidden = IsUiPlaneHiddenRequested();
  if (hidden != ui_plane_hidden_) {
    ui_plane_hidden_ = hidden;
    JNIEnv* env = base::android::AttachCurrentThread();
    Java_ContentViewRenderView_setUiPlaneHidden(env, java_obj_, hidden);
  }
}

void ContentViewRenderView::InitCompositor() {
  if (!compositor_) {
    compositor_.reset(content::Compositor::Create(this, root_window_));
    if (features::IsCobaltHideUiPlaneInEglModeEnabled()) {
      compositor_->SetDidSwapBuffersCallbackEnabled(true);
    }
    // The cc::slim compositor defaults to an opaque white background. We set it
    // to transparent here so that the underlying Android window background
    // (which automatically respects light/dark mode) shows through before the
    // WebContents has finished loading and painting its own background.
    compositor_->SetBackgroundColor(SK_ColorTRANSPARENT);
  }
}

}  // namespace cobalt
