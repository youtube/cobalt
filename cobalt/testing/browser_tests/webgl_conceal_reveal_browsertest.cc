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

#include "base/functional/callback.h"
#include "base/location.h"
#include "base/run_loop.h"
#include "base/test/bind.h"
#include "base/test/scoped_feature_list.h"
#include "build/build_config.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "cobalt/testing/browser_tests/webgl_browsertest_utils.h"
#include "components/viz/client/frame_eviction_manager.h"
#include "content/browser/gpu/gpu_process_host.h"
#include "content/browser/renderer_host/render_process_host_impl.h"
#include "content/public/browser/gpu_utils.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "gpu/config/gpu_finch_features.h"
#include "gpu/ipc/common/memory_stats.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "services/viz/privileged/mojom/gl/gpu_service.mojom.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_ANDROID)
#include "content/browser/renderer_host/compositor_impl_android.h"
#include "ui/android/window_android.h"
#endif

namespace cobalt {

namespace {

// Sets up a WebGL canvas with a compiled shader program and VBO on the page,
// and exposes helpers to draw a full-screen triangle in a known color and read
// it back, and to count webglcontextlost events.
constexpr char kSetUpWebGLScript[] = R"(
(noContext) => {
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
    return noContext;
  }
  const vsSource =
      'attribute vec2 p;\n' +
      'void main() { gl_Position = vec4(p, 0.0, 1.0); }';
  const fsSource =
      'precision mediump float;\n' +
      'uniform vec3 uColor;\n' +
      'void main() { gl_FragColor = vec4(uColor, 1.0); }';
  function compile(type, source) {
    const shader = gl.createShader(type);
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    return gl.getShaderParameter(shader, gl.COMPILE_STATUS) ? shader : null;
  }
  const vs = compile(gl.VERTEX_SHADER, vsSource);
  const fs = compile(gl.FRAGMENT_SHADER, fsSource);
  if (!vs || !fs) {
    return 'shader compile failed';
  }
  const program = gl.createProgram();
  gl.attachShader(program, vs);
  gl.attachShader(program, fs);
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
    return 'program link failed';
  }
  gl.useProgram(program);
  const colorLocation = gl.getUniformLocation(program, 'uColor');
  if (!colorLocation) {
    return 'uniform lookup failed';
  }
  const buffer = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]),
                gl.STATIC_DRAW);
  const posLocation = gl.getAttribLocation(program, 'p');
  gl.enableVertexAttribArray(posLocation);
  gl.vertexAttribPointer(posLocation, 2, gl.FLOAT, false, 0, 0);
  gl.viewport(0, 0, 64, 64);

  window.webglDrawAndReadBack = (r, g, b) => {
    if (gl.isContextLost()) {
      return 'context lost';
    }
    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.useProgram(program);
    gl.uniform3f(colorLocation, r / 255, g / 255, b / 255);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    const pixel = new Uint8Array(4);
    gl.readPixels(32, 32, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
    const error = gl.getError();
    if (error !== gl.NO_ERROR) {
      return 'GL error ' + error;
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
}
)";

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

  // Performs a synchronous Mojo round-trip to the renderer so prior async
  // lifecycle IPCs (`WasHidden()` / `WasShown()`) are guaranteed to have been
  // processed before the next step runs.
  void FlushRendererProcessState() {
    base::RunLoop loop;
    auto* rph = static_cast<content::RenderProcessHostImpl*>(
        shell()->web_contents()->GetPrimaryMainFrame()->GetProcess());
    rph->GetRendererInterface()->PurgeResourceCache(loop.QuitClosure());
    loop.Run();
  }

  // Performs a synchronous round-trip to the GPU main thread via CallOnUI() so
  // that prior lifecycle calls posted via CallOnUI() (such as
  // RestoreGpuProcessOnUI()'s OnForegrounded()) have completed.
  bool FlushGpuMainThread() {
    base::RunLoop loop;
    bool flushed = false;
    content::GpuProcessHost::CallOnUI(
        FROM_HERE, content::GPU_PROCESS_KIND_SANDBOXED,
        /*force_create=*/false,
        base::BindLambdaForTesting([&](content::GpuProcessHost* gpu_host) {
          if (!gpu_host || !gpu_host->gpu_service()) {
            ADD_FAILURE() << "GpuProcessHost or gpu_service is null";
            loop.Quit();
            return;
          }
          gpu_host->gpu_service()->GetVideoMemoryUsageStats(
              mojo::WrapCallbackWithDropHandler(
                  base::OnceCallback<void(const gpu::VideoMemoryUsageStats&)>(
                      base::BindLambdaForTesting(
                          [&](const gpu::VideoMemoryUsageStats&) {
                            flushed = true;
                            loop.Quit();
                          })),
                  base::BindLambdaForTesting([&]() {
                    ADD_FAILURE()
                        << "GetVideoMemoryUsageStats callback was dropped";
                    loop.Quit();
                  })));
        }));
    loop.Run();
    return flushed;
  }

  // Simulates Cobalt's conceal sequence: hide the page and window, evict
  // frames, and run the background GPU cleanup.
  void Conceal() {
    shell()->web_contents()->WasHidden();
    FlushRendererProcessState();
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
    ASSERT_TRUE(FlushGpuMainThread());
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
    FlushRendererProcessState();
  }

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(WebGLConcealRevealBrowserTest, ContextSurvives) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(content::NavigateToURL(
      shell()->web_contents(), embedded_test_server()->GetURL("/title1.html")));
  const std::string setup =
      content::EvalJs(
          shell()->web_contents(),
          content::JsReplace(std::string("(") + kSetUpWebGLScript + ")($1)",
                             kWebGLNoContext))
          .ExtractString();
  const std::string gl_renderer = GetGlRenderer();
  if (setup == kWebGLNoContext && !gl_renderer.empty() &&
      !UsesAngle(gl_renderer)) {
    GTEST_SKIP() << "WebGL unavailable on a non-ANGLE GL renderer: "
                 << gl_renderer;
  }
  ASSERT_EQ("ok", setup);

  Conceal();
  ASSERT_NO_FATAL_FAILURE(Reveal());

  EXPECT_EQ(0,
            content::EvalJs(shell()->web_contents(), "window.webglLostCount"));
  EXPECT_EQ("ok", content::EvalJs(shell()->web_contents(),
                                  "window.webglDrawAndReadBack(32, 200, 96)"));
}

}  // namespace cobalt
