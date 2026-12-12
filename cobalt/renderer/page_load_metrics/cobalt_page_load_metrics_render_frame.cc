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

#include "cobalt/renderer/page_load_metrics/cobalt_page_load_metrics_render_frame.h"

#include "base/feature_list.h"
#include "cobalt/common/page_load_metrics/features.h"
#include "components/page_load_metrics/renderer/metrics_render_frame_observer.h"

namespace cobalt {

void MaybeCreatePageLoadMetricsRenderFrameObserver(
    content::RenderFrame* render_frame) {
  if (!base::FeatureList::IsEnabled(features::kCobaltPageLoadMetrics)) {
    return;
  }
  // Self-owned; deleted in OnDestruct().
  new page_load_metrics::MetricsRenderFrameObserver(render_frame);
}

}  // namespace cobalt
