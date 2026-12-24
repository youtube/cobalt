// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#ifndef COBALT_BROWSER_COBALT_BROWSER_INTERFACE_BINDERS_H_
#define COBALT_BROWSER_COBALT_BROWSER_INTERFACE_BINDERS_H_

#include <optional>

#include "mojo/public/cpp/bindings/binder_map.h"

namespace content {
class RenderFrameHost;
}  // namespace content

namespace cobalt {

// Whether `render_frame_host` may use the Cobalt-specific Mojo interfaces
// registered by PopulateCobaltFrameBinders(): it is the outermost main frame,
// or it is same-origin with it.
bool MayUseCobaltInterfaces(content::RenderFrameHost* render_frame_host);

// Registers binders for Cobalt-specific, document-scoped Mojo interfaces.
// Requests for first-party-gated interfaces from frames that may not use them
// are dropped. (H5vccUpdater / H5vccUpdaterSideloading are gated separately;
// media::mojom::PlatformWindowProvider remains open to all frames.)
void PopulateCobaltFrameBinders(
    std::optional<int64_t> app_startup_timestamp,
    content::RenderFrameHost* render_frame_host,
    mojo::BinderMapWithContext<content::RenderFrameHost*>* binder_map);

}  // namespace cobalt

#endif  // COBALT_BROWSER_COBALT_BROWSER_INTERFACE_BINDERS_H_
