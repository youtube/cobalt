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

#include <string>

#include "base/run_loop.h"
#include "base/test/bind.h"
#include "base/test/scoped_feature_list.h"
#include "build/build_config.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "components/viz/client/frame_eviction_manager.h"
#include "content/browser/gpu/gpu_data_manager_impl.h"
#include "content/browser/gpu/gpu_process_host.h"
#include "content/public/browser/gpu_utils.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/config/gpu_info.h"
#include "gpu/ipc/common/memory_stats.h"
#include "services/viz/privileged/mojom/gl/gpu_service.mojom.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_ANDROID)
#include "content/browser/renderer_host/compositor_impl_android.h"
#include "ui/android/window_android.h"
#endif

namespace cobalt {

namespace {

// Sets up a WebGL canvas on the page and exposes helpers to draw a known color
// and read it back, and to count webglcontextlost events.
constexpr char kSetUpWebGLScript[] = R"(
(() => {
  const canvas = document.createElement('canvas');
  canvas.width = 64;
  canvas.height = 64;
  document.body.appendChild(canvas);
  window.webglLostCount = 0;
  canvas.addEventListener('webglcontextlost', () => {
    ++window.webglLostCount;
  });
  const gl = canvas.getContext('webgl', {preserveDrawingBuffer: true});
  if (!gl) {
    return 'getContext returned null';
  }
  window.webglDrawAndReadBack = (r, g, b) => {
    if (gl.isContextLost()) {
      return 'context lost';
    }
    gl.clearColor(r / 255, g / 255, b / 255, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const pixel = new Uint8Array(4);
    gl.readPixels(32, 32, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
    if (gl.getError() !== gl.NO_ERROR) {
      return 'GL error';
    }
    const expected = [r, g, b, 255];
    for (let i = 0; i < 4; ++i) {
      if (Math.abs(pixel[i] - expected[i]) > 2) {
        return 'unexpected pixel ' + Array.from(pixel).join(',');
      }
    }
    return 'ok';
  };
  return window.webglDrawAndReadBack(255, 64, 128);
})()
)";

// Returns true if WebGL is expected to work: the GPU runs through ANGLE.
// Some CI configurations have no usable GL, and WebGL is unavailable there.
bool UsesAngle() {
  return content::GpuDataManagerImpl::GetInstance()
             ->GetGPUInfo()
             .gl_renderer.find("ANGLE") != std::string::npos;
}

}  // namespace

// With CobaltKeepWebGLContextsOnBackground enabled, checks that a WebGL context
// survives the app being concealed and revealed (e.g. pressing Home and coming
// back). Pages own their WebGL state and often don't handle
// webglcontextrestored, so losing the context on conceal leaves the canvas
// blank after reveal (b/590197806).
class WebGLConcealRevealBrowserTest : public content::ContentBrowserTest {
 public:
  WebGLConcealRevealBrowserTest() {
    feature_list_.InitAndEnableFeature(
        features::kCobaltKeepWebGLContextsOnBackground);
  }

 protected:
  void SetUp() override {
    // Browser tests disable GL drawing by default; the pixel checks need it.
    EnablePixelOutput();
    ContentBrowserTest::SetUp();
  }

  // Performs a synchronous round-trip to the GPU main thread so that prior
  // lifecycle calls posted to it have completed.
  void FlushGpuMainThread() {
    base::RunLoop loop;
    auto* gpu_host = content::GpuProcessHost::Get();
    ASSERT_NE(gpu_host, nullptr);
    gpu_host->gpu_service()->GetVideoMemoryUsageStats(
        base::BindLambdaForTesting(
            [&](const gpu::VideoMemoryUsageStats&) { loop.Quit(); }));
    loop.Run();
  }

  // Simulates Cobalt's conceal sequence: hide the page and window, evict
  // frames, and run the background GPU cleanup.
  void Conceal() {
    shell()->web_contents()->WasHidden();
#if BUILDFLAG(IS_ANDROID)
    if (auto* window = shell()->web_contents()->GetTopLevelNativeWindow()) {
      if (auto* compositor =
              static_cast<content::CompositorImpl*>(window->GetCompositor())) {
        compositor->SetVisibleForTesting(false);
      }
    }
#else
    content::Shell::GetPlatform()->ConcealShell(shell());
#endif
    viz::FrameEvictionManager::GetInstance()->PurgeAllUnlockedFrames();

    base::RunLoop cleanup_loop;
    content::CleanupGpuProcessOnUI(cleanup_loop.QuitClosure());
    cleanup_loop.Run();
  }

  // Simulates Cobalt's reveal sequence: restore the GPU service, show the
  // window and the page.
  void Reveal() {
    content::RestoreGpuProcessOnUI();
    FlushGpuMainThread();
#if BUILDFLAG(IS_ANDROID)
    if (auto* window = shell()->web_contents()->GetTopLevelNativeWindow()) {
      if (auto* compositor =
              static_cast<content::CompositorImpl*>(window->GetCompositor())) {
        compositor->SetVisibleForTesting(true);
      }
    }
#else
    content::Shell::GetPlatform()->RevealShell(shell());
#if defined(USE_AURA) && BUILDFLAG(IS_STARBOARD)
    content::Shell::GetPlatform()->MapWindowShell(shell());
#endif
#endif
    shell()->web_contents()->WasShown();
  }

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(WebGLConcealRevealBrowserTest, ContextSurvives) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(content::NavigateToURL(
      shell()->web_contents(), embedded_test_server()->GetURL("/title1.html")));
  const std::string setup =
      content::EvalJs(shell()->web_contents(), kSetUpWebGLScript)
          .ExtractString();
  if (setup == "getContext returned null" && !UsesAngle()) {
    GTEST_SKIP() << "WebGL unavailable on a non-ANGLE GL renderer";
  }
  ASSERT_EQ("ok", setup);

  Conceal();
  Reveal();

  EXPECT_EQ(0,
            content::EvalJs(shell()->web_contents(), "window.webglLostCount"));
  EXPECT_EQ("ok", content::EvalJs(shell()->web_contents(),
                                  "window.webglDrawAndReadBack(32, 200, 96)"));
}

}  // namespace cobalt
