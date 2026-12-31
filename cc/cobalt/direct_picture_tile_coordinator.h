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

#ifndef CC_COBALT_DIRECT_PICTURE_TILE_COORDINATOR_H_
#define CC_COBALT_DIRECT_PICTURE_TILE_COORDINATOR_H_

#include <stddef.h>
#include <stdint.h>

#include <unordered_set>
#include <vector>

#include "base/containers/flat_set.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "cc/cc_export.h"
#include "cc/paint/draw_image.h"
#include "cc/paint/image_id.h"
#include "cc/paint/target_color_params.h"
#include "cc/raster/task_graph_runner.h"
#include "cc/raster/tile_task.h"
#include "cc/tiles/checker_image_tracker.h"
#include "cc/tiles/tile.h"
#include "cc/tiles/tile_priority.h"
#include "components/viz/common/quads/cobalt_direct_picture_payload.h"
#include "components/viz/common/quads/picture_draw_quad.h"
#include "ui/gfx/geometry/rect.h"

namespace cc {

class PictureLayerTiling;
class PictureLayerTilingClient;
class PictureLayerTilingSet;
class TileManager;

namespace cobalt {

// Owns Cobalt's direct PictureDrawQuad tile-handoff, image-upload scheduling,
// and GPU-commit synchronization state on behalf of TileManager. Allocated
// only when TileManagerSettings::use_direct_picture_quads_when_static is true.
class CC_EXPORT DirectPictureTileCoordinator {
 public:
  explicit DirectPictureTileCoordinator(TileManager* tile_manager);
  DirectPictureTileCoordinator(const DirectPictureTileCoordinator&) = delete;
  DirectPictureTileCoordinator& operator=(const DirectPictureTileCoordinator&) =
      delete;
  ~DirectPictureTileCoordinator();

  scoped_refptr<const viz::CobaltDirectPictureImagePayload>
  CreateDirectPictureImagePayload(
      const PictureLayerTilingClient* tiling_client,
      const gfx::Rect& enclosing_layer_rect,
      float contents_scale_key,
      WhichTree tree,
      const TargetColorParams& target_color_params,
      viz::PictureDrawQuad::ImageAnimationMap* out_image_animation_map);

  // Inspects direct-mode tiles before GPU memory assignment, pinning cached
  // images on animating tiles, running solid-color analysis on static tiles,
  // queueing checkered images, and deferring texture handoff until direct
  // image uploads are committed. Returns true if any tile texture was freed.
  bool ProcessDirectPictureTiles(
      std::vector<DrawImage>* out_direct_picture_images,
      CheckerImageTracker::ImageDecodeQueue* direct_picture_checker_queue);

  // Converts direct-picture images into foreground decode/upload tasks in
  // |graph| and returns the previous frame's tasks so
  // TileManager::ScheduleTasks can keep them alive past
  // TileTaskManager::ScheduleTasks().
  std::vector<scoped_refptr<TileTask>> ScheduleDirectPictureTasks(
      std::vector<DrawImage> new_direct_picture_images,
      TaskGraph* graph,
      size_t* priority,
      size_t* all_count,
      TileTask* all_done_task);

  void OnDidFinishRunningAllTileTasks();
  void OnDirectPictureImageUploadsCommitted(
      std::vector<uint32_t> awaited_upload_ids,
      PaintImageIdFlatSet updated_images,
      bool waited_on_sync_token);
  void OnTileCreated(const Tile* tile);
  void OnTileReleased(Tile::Id tile_id);
  void TrackDirectPictureTilingSet(const PictureLayerTilingSet* tiling_set);

  // Releases locked direct-picture images and pending handoff/SyncToken state
  // while leaving any in-flight decode/upload TileTasks alive until the next
  // ScheduleTasks() or CleanUp(). Called from LayerTreeHostImpl::ClearCaches()
  // before ImageDecodeCache::ClearCache().
  void ClearLockedImagesAndPendingHandoffs();

  // Called from TileManager::FinishTasksAndCleanUp() before
  // ImageController::SetImageDecodeCache(nullptr): unrefs all locked direct
  // images, clears handoff state, and invalidates pending SyncToken callbacks.
  void CleanUp();

  bool HasPendingDirectPictureImageUpdates() const {
    return has_pending_direct_picture_image_updates_;
  }
  bool HasLockedImages() const {
    return !direct_picture_locked_images_.empty();
  }
  size_t tracked_direct_tile_count_for_testing() const {
    return direct_mode_tiles_.size();
  }
  size_t failed_upload_id_count_for_testing() const {
    return failed_direct_upload_ids_.size();
  }

 private:
  struct ResidentImageKey {
    PaintImage::Id image_id = PaintImage::kInvalidId;
    uint32_t frame_index = 0;
    uint32_t scale_x_bits = 0;
    uint32_t scale_y_bits = 0;
    uint8_t filter_quality = 0;

    auto operator<=>(const ResidentImageKey&) const = default;
  };

  bool IsUploadPending(const ImageDecodeCache* cache,
                       const DrawImage& draw_image,
                       uint32_t* out_upload_id = nullptr) const;
  bool IsImageCachedForAnimatingTile(const ImageDecodeCache* cache,
                                     const DrawImage& draw_image,
                                     uint64_t eviction_generation,
                                     size_t frame_index);

  raw_ptr<TileManager> tile_manager_;
  std::unordered_set<Tile::Id> direct_mode_tiles_;
  std::vector<DrawImage> direct_picture_locked_images_;
  std::vector<scoped_refptr<TileTask>> direct_picture_image_tasks_;
  std::unordered_set<Tile::Id> tiles_pending_direct_picture_handoff_;
  base::flat_set<uint32_t> failed_direct_upload_ids_;
  PaintImageIdFlatSet pending_updated_direct_images_;
  uint64_t verified_resident_generation_ = 0;
  base::flat_set<ResidentImageKey> verified_resident_images_;
  bool has_pending_direct_picture_image_updates_ = false;
  base::WeakPtrFactory<DirectPictureTileCoordinator> weak_factory_{this};
};

}  // namespace cobalt
}  // namespace cc

#endif  // CC_COBALT_DIRECT_PICTURE_TILE_COORDINATOR_H_
