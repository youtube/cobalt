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

#include "gpu/command_buffer/service/service_utils.h"

#include "base/test/scoped_feature_list.h"
#include "gpu/config/gpu_finch_features.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gl/gl_utils.h"

namespace gpu::gles2 {

namespace {

// Temporarily overrides global GL driver workarounds for the stack-scoped
// lifetime of a test case and restores the previous workarounds on destruction.
// Not thread-safe; construct and destroy on the test main thread.
class ScopedGlWorkarounds {
 public:
  explicit ScopedGlWorkarounds(const gl::GlWorkarounds& workarounds)
      : previous_(gl::GetGlWorkarounds()) {
    gl::SetGlWorkarounds(workarounds);
  }
  ~ScopedGlWorkarounds() { gl::SetGlWorkarounds(previous_); }

 private:
  gl::GlWorkarounds previous_;
};

}  // namespace

// Verifies that when Cobalt starts up on a device without an ES 2-only driver
// workaround, compositor GL context creation requests OpenGL ES 3.2 so the
// runtime negotiates the highest ES 3.x version supported by ANGLE and the GPU.
TEST(ServiceUtilsTest, GenerateGLContextAttribsForCompositorRequestsEs32) {
  gl::GlWorkarounds workarounds;
  workarounds.disable_es3gl_context = false;
  ScopedGlWorkarounds scoped_workarounds(workarounds);

  const gl::GLContextAttribs passthrough_attribs =
      GenerateGLContextAttribsForCompositor(
          /*use_passthrough_cmd_decoder=*/true);
  EXPECT_EQ(passthrough_attribs.client_major_es_version, 3);
  EXPECT_EQ(passthrough_attribs.client_minor_es_version, 2);

  const gl::GLContextAttribs validating_attribs =
      GenerateGLContextAttribsForCompositor(
          /*use_passthrough_cmd_decoder=*/false);
  EXPECT_EQ(validating_attribs.client_major_es_version, 3);
  EXPECT_EQ(validating_attribs.client_minor_es_version, 2);
}

// Verifies that disabling the CobaltMaximizeCompositorEsVersion killswitch
// reverts compositor context requests back to OpenGL ES 3.0.
TEST(ServiceUtilsTest,
     GenerateGLContextAttribsForCompositorRespectsKillswitch) {
  base::test::ScopedFeatureList scoped_feature_list;
  scoped_feature_list.InitAndDisableFeature(
      features::kCobaltMaximizeCompositorEsVersion);

  gl::GlWorkarounds workarounds;
  workarounds.disable_es3gl_context = false;
  ScopedGlWorkarounds scoped_workarounds(workarounds);

  const gl::GLContextAttribs attribs = GenerateGLContextAttribsForCompositor(
      /*use_passthrough_cmd_decoder=*/true);
  EXPECT_EQ(attribs.client_major_es_version, 3);
  EXPECT_EQ(attribs.client_minor_es_version, 0);
}

// Verifies that when a device requires the disable_es3gl_context driver
// workaround, Cobalt falls back to requesting OpenGL ES 2.0 for the compositor
// context so ES 2-only GPUs initialize cleanly.
TEST(ServiceUtilsTest,
     GenerateGLContextAttribsForCompositorRespectsDisableEs3Workaround) {
  gl::GlWorkarounds workarounds;
  workarounds.disable_es3gl_context = true;
  ScopedGlWorkarounds scoped_workarounds(workarounds);

  const gl::GLContextAttribs attribs = GenerateGLContextAttribsForCompositor(
      /*use_passthrough_cmd_decoder=*/true);
  EXPECT_EQ(attribs.client_major_es_version, 2);
  EXPECT_EQ(attribs.client_minor_es_version, 0);
}

}  // namespace gpu::gles2
