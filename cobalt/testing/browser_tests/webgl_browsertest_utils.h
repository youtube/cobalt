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

#ifndef COBALT_TESTING_BROWSER_TESTS_WEBGL_BROWSERTEST_UTILS_H_
#define COBALT_TESTING_BROWSER_TESTS_WEBGL_BROWSERTEST_UTILS_H_

#include <string>
#include <string_view>

namespace cobalt {

// Error string returned by WebGL browser test scripts when canvas.getContext()
// returns null.
inline constexpr char kWebGLNoContext[] = "getContext returned null";

// Returns the active GPU's GL_RENDERER string, or an empty string if GL/GPU
// initialization failed or has not populated GPUInfo.
std::string GetGlRenderer();

// Returns true if |gl_renderer| indicates the GPU is running through ANGLE.
// Callers deciding whether to GTEST_SKIP should also require
// !gl_renderer.empty() so total GL/GPU initialization failures fail loudly.
bool UsesAngle(std::string_view gl_renderer);

}  // namespace cobalt

#endif  // COBALT_TESTING_BROWSER_TESTS_WEBGL_BROWSERTEST_UTILS_H_
