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

#ifndef COBALT_RENDERER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_RENDER_FRAME_H_
#define COBALT_RENDERER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_RENDER_FRAME_H_

namespace content {
class RenderFrame;
}  // namespace content

namespace cobalt {

// Creates a self-owned page_load_metrics::MetricsRenderFrameObserver for
// |render_frame| if features::kCobaltPageLoadMetrics is enabled. It sends
// Blink's web vitals to the browser process. Shared by
// CobaltContentRendererClient and the browser test renderer client.
void MaybeCreatePageLoadMetricsRenderFrameObserver(
    content::RenderFrame* render_frame);

}  // namespace cobalt

#endif  // COBALT_RENDERER_PAGE_LOAD_METRICS_COBALT_PAGE_LOAD_METRICS_RENDER_FRAME_H_
