// Copyright 2020 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef THIRD_PARTY_BLINK_RENDERER_PLATFORM_WIDGET_COMPOSITING_LAYER_TREE_SETTINGS_H_
#define THIRD_PARTY_BLINK_RENDERER_PLATFORM_WIDGET_COMPOSITING_LAYER_TREE_SETTINGS_H_

#include "build/build_config.h"
#include "cc/trees/layer_tree_settings.h"
#include "third_party/blink/renderer/platform/platform_export.h"
#include "ui/gfx/geometry/size.h"

namespace blink {

PLATFORM_EXPORT cc::ManagedMemoryPolicy GetGpuMemoryPolicy(
    const cc::ManagedMemoryPolicy& default_policy,
    const gfx::Size& initial_screen_size,
    float initial_device_scale_factor);

#if BUILDFLAG(IS_COBALT)
// Returns Cobalt's default GPU tile memory budget, in MB, for platforms where
// the budget is capped by default (Android TV, and other 32-bit platforms). The
// budget steps up with the UI resolution in physical pixels and is capped at
// 1/8 of the device's physical memory, but never below the 1080p budget.
// |physical_memory_mb| <= 0 means unknown.
PLATFORM_EXPORT size_t
GetCobaltDefaultGpuMemoryLimitMB(const gfx::Size& screen_size,
                                 float device_scale_factor,
                                 int physical_memory_mb);

// Computes the concurrent async image decode worker count for Cobalt direct
// tiling given |requested_workers| (0 selects the automatic core-based cap:
// clamp(cores / 2, 1, kMaxConcurrentCobaltImageDecodes)).
PLATFORM_EXPORT size_t
GetCobaltAsyncImageDecodeWorkerCount(int requested_workers, int num_processors);
#endif  // BUILDFLAG(IS_COBALT)

cc::LayerTreeSettings GenerateLayerTreeSettings(
    bool has_compositor,
    bool is_for_embedded_frame,
    bool is_for_scalable_page,
    const gfx::Size& initial_screen_size,
    float initial_device_scale_factor);

}  // namespace blink

#endif  // THIRD_PARTY_BLINK_RENDERER_PLATFORM_WIDGET_COMPOSITING_LAYER_TREE_SETTINGS_H_
