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

#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "content/browser/gpu/gpu_data_manager_impl.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "gpu/config/gpu_info.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cobalt {

namespace {

// Creates a WebGL context of the given type, draws a full-screen triangle in
// a known color and reads back the center pixel. Resolves to "ok" on success,
// or to a short description of the first failure.
constexpr char kNoContext[] = "getContext returned null";

constexpr char kDrawAndReadBackScript[] = R"(
(contextType) => {
  const canvas = document.createElement('canvas');
  canvas.width = 64;
  canvas.height = 64;
  let lost = false;
  canvas.addEventListener('webglcontextlost', () => { lost = true; });
  const gl = canvas.getContext(contextType, {preserveDrawingBuffer: true});
  if (!gl) {
    return 'getContext returned null';
  }
  const webgl2 = contextType === 'webgl2';
  const vsSource = webgl2
      ? '#version 300 es\nin vec2 p;\n' +
        'void main() { gl_Position = vec4(p, 0.0, 1.0); }'
      : 'attribute vec2 p;\n' +
        'void main() { gl_Position = vec4(p, 0.0, 1.0); }';
  const fsSource = webgl2
      ? '#version 300 es\nprecision mediump float;\nout vec4 color;\n' +
        'void main() { color = vec4(1.0, 0.25, 0.5, 1.0); }'
      : 'precision mediump float;\n' +
        'void main() { gl_FragColor = vec4(1.0, 0.25, 0.5, 1.0); }';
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
  const buffer = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]),
                gl.STATIC_DRAW);
  const location = gl.getAttribLocation(program, 'p');
  gl.enableVertexAttribArray(location);
  gl.vertexAttribPointer(location, 2, gl.FLOAT, false, 0, 0);
  gl.viewport(0, 0, 64, 64);
  gl.clearColor(0, 0, 0, 1);
  gl.clear(gl.COLOR_BUFFER_BIT);
  gl.drawArrays(gl.TRIANGLES, 0, 3);
  const pixel = new Uint8Array(4);
  gl.readPixels(32, 32, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
  const error = gl.getError();
  if (error !== gl.NO_ERROR) {
    return 'GL error ' + error;
  }
  if (lost || gl.isContextLost()) {
    return 'context lost';
  }
  const expected = [255, 64, 128, 255];
  for (let i = 0; i < 4; ++i) {
    if (Math.abs(pixel[i] - expected[i]) > 2) {
      return 'unexpected pixel ' + Array.from(pixel).join(',');
    }
  }
  return 'ok';
}
)";

// Returns true if WebGL is expected to work: the GPU runs through ANGLE.
// Some CI configurations have no usable GL, and WebGL is unavailable there.
bool UsesAngle() {
  return content::GpuDataManagerImpl::GetInstance()
             ->GetGPUInfo()
             .gl_renderer.find("ANGLE") != std::string::npos;
}

}  // namespace

// Checks that WebGL works end to end: a context can be created, shaders
// compile and link, and drawing produces the expected pixels. On devices whose
// native EGL is not ANGLE (e.g. RDK), this exercises ANGLE running on top of
// the platform driver (b/587474870).
class WebGLBrowserTest : public content::ContentBrowserTest {
 protected:
  void SetUp() override {
    // Browser tests disable GL drawing by default; the pixel checks need it.
    EnablePixelOutput();
    ContentBrowserTest::SetUp();
  }

  std::string DrawAndReadBack(const std::string& context_type) {
    return content::EvalJs(
               shell()->web_contents(),
               content::JsReplace(
                   std::string("(") + kDrawAndReadBackScript + ")($1)",
                   context_type))
        .ExtractString();
  }
};

IN_PROC_BROWSER_TEST_F(WebGLBrowserTest, WebGL1DrawAndReadBack) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(content::NavigateToURL(
      shell()->web_contents(), embedded_test_server()->GetURL("/title1.html")));
  const std::string result = DrawAndReadBack("webgl");
  if (result == kNoContext && !UsesAngle()) {
    GTEST_SKIP() << "WebGL unavailable on a non-ANGLE GL renderer";
  }
  EXPECT_EQ("ok", result);
}

IN_PROC_BROWSER_TEST_F(WebGLBrowserTest, WebGL2DrawAndReadBack) {
  ASSERT_TRUE(embedded_test_server()->Start());
  ASSERT_TRUE(content::NavigateToURL(
      shell()->web_contents(), embedded_test_server()->GetURL("/title1.html")));
  const std::string result = DrawAndReadBack("webgl2");
  if (result == kNoContext && !UsesAngle()) {
    GTEST_SKIP() << "WebGL unavailable on a non-ANGLE GL renderer";
  }
  EXPECT_EQ("ok", result);
}

}  // namespace cobalt
