// Copyright 2017 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CC_TILES_TILE_MANAGER_SETTINGS_H_
#define CC_TILES_TILE_MANAGER_SETTINGS_H_

#include "build/build_config.h"
#include "cc/cc_export.h"

#if BUILDFLAG(IS_COBALT)
#include <stddef.h>
#endif  // BUILDFLAG(IS_COBALT)

namespace cc {

#if BUILDFLAG(IS_COBALT)
// Upper bound on concurrent out-of-raster image decodes and ThreadPool decode
// workers when Cobalt parallel decoding is enabled. Capping at 4 limits peak
// transient decode memory and CPU contention with raster workers; 4-core
// devices typically clamp further to cores / 2 (2 workers).
inline constexpr size_t kMaxConcurrentCobaltImageDecodes = 4;
#endif  // BUILDFLAG(IS_COBALT)

struct CC_EXPORT TileManagerSettings {
  bool use_partial_raster = false;
  bool enable_checker_imaging = false;
  size_t min_image_bytes_to_checker = 1 * 1024 * 1024;
  bool needs_notify_ready_to_draw = true;
#if BUILDFLAG(IS_COBALT)
  bool checker_images_without_async_hint = false;
  bool allow_parallel_image_worker_tasks = false;
  size_t max_concurrent_image_decodes = kMaxConcurrentCobaltImageDecodes;
  bool use_direct_picture_quads_when_static = false;
  bool single_tile_visible_interest_area = false;
#endif  // BUILDFLAG(IS_COBALT)
};

}  // namespace cc

#endif  // CC_TILES_TILE_MANAGER_SETTINGS_H_
