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

#include "cc/cobalt/direct_picture_tile_coordinator.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "cc/paint/display_item_list.h"
#include "cc/raster/raster_source.h"
#include "cc/raster/task_category.h"
#include "cc/resources/resource_pool.h"
#include "cc/tiles/image_decode_cache.h"
#include "cc/tiles/picture_layer_tiling.h"
#include "cc/tiles/tile_draw_info.h"
#include "cc/tiles/tile_manager.h"
#include "cc/tiles/tile_manager_client.h"
#include "third_party/skia/include/core/SkColor.h"

namespace cc::cobalt {
namespace {

constexpr bool kUseColorEstimator = true;

bool IsForegroundCategory(uint16_t category) {
  switch (static_cast<TaskCategory>(category)) {
    case TASK_CATEGORY_NONCONCURRENT_FOREGROUND:
    case TASK_CATEGORY_FOREGROUND:
      return true;
    case TASK_CATEGORY_BACKGROUND:
    case TASK_CATEGORY_BACKGROUND_WITH_NORMAL_THREAD_PRIORITY:
      return false;
  }
  return false;
}

}  // namespace

DirectPictureTileCoordinator::DirectPictureTileCoordinator(
    TileManager* tile_manager)
    : tile_manager_(tile_manager) {
  DCHECK(tile_manager_);
}

DirectPictureTileCoordinator::~DirectPictureTileCoordinator() = default;

void DirectPictureTileCoordinator::ClearLockedImagesAndPendingHandoffs() {
  if (!direct_picture_locked_images_.empty()) {
    tile_manager_->image_controller_.UnrefImages(direct_picture_locked_images_);
    direct_picture_locked_images_.clear();
  }
  tiles_pending_direct_picture_handoff_.clear();
  has_pending_direct_picture_image_updates_ = false;
  weak_factory_.InvalidateWeakPtrs();
}

void DirectPictureTileCoordinator::CleanUp() {
  ClearLockedImagesAndPendingHandoffs();
  direct_picture_image_tasks_.clear();
}

void DirectPictureTileCoordinator::OnTileReleased(Tile::Id tile_id) {
  tiles_pending_direct_picture_handoff_.erase(tile_id);
}

scoped_refptr<const viz::CobaltDirectPictureImagePayload>
DirectPictureTileCoordinator::CreateDirectPictureImagePayload(
    const PictureLayerTilingClient* tiling_client,
    const gfx::Rect& enclosing_layer_rect,
    float contents_scale_key,
    WhichTree tree,
    const TargetColorParams& target_color_params,
    viz::PictureDrawQuad::ImageAnimationMap* out_image_animation_map) {
  DCHECK(tiling_client);
  std::vector<const DrawImage*> images_in_rect =
      tiling_client->GetDiscardableImagesInRect(enclosing_layer_rect);
  auto payload = base::MakeRefCounted<viz::CobaltDirectPictureImagePayload>();
  if (images_in_rect.empty()) {
    return payload;
  }

  ImageDecodeCache* cache = tile_manager_->image_controller_.cache();
  std::vector<std::pair<PaintImage::Id, viz::CobaltDirectPictureImageBinding>>
      bindings;
  bindings.reserve(images_in_rect.size());
  std::vector<PaintImage::Id> skipped;

  for (const auto* original_draw_image : images_in_rect) {
    const PaintImage& paint_image = original_draw_image->paint_image();
    if (paint_image.IsPaintWorklet()) {
      continue;
    }
    const size_t frame_index =
        tile_manager_->client_->GetFrameIndexForImage(paint_image, tree);
    if (out_image_animation_map && paint_image.ShouldAnimate()) {
      (*out_image_animation_map)[paint_image.stable_id()] = frame_index;
    }
    DrawImage draw_image(*original_draw_image, contents_scale_key, frame_index,
                         target_color_params);
    if (tile_manager_->checker_image_tracker_.ShouldCheckerImage(draw_image,
                                                                 tree)) {
      skipped.push_back(paint_image.stable_id());
      continue;
    }
    if (!cache || !cache->UseCacheForDrawImage(draw_image)) {
      continue;
    }
    std::optional<ImageDecodeCache::DirectPictureImageBinding> binding =
        cache->GetUploadedImageBindingForDirectPicture(draw_image);
    if (binding.has_value()) {
      viz::CobaltDirectPictureImageBinding quad_binding;
      quad_binding.transfer_cache_id = binding->transfer_cache_id;
      quad_binding.scale_adjustment = binding->scale_adjustment;
      quad_binding.filter_quality = binding->filter_quality;
      bindings.emplace_back(paint_image.stable_id(), quad_binding);
    } else {
      skipped.push_back(paint_image.stable_id());
    }
  }

  payload->image_bindings =
      base::flat_map<PaintImage::Id, viz::CobaltDirectPictureImageBinding>(
          std::move(bindings));
  std::erase_if(skipped, [&](PaintImage::Id id) {
    return payload->image_bindings.contains(id);
  });
  payload->skipped_images = PaintImageIdFlatSet(std::move(skipped));
  return payload;
}

bool DirectPictureTileCoordinator::ProcessDirectPictureTiles(
    std::vector<DrawImage>* out_direct_picture_images,
    CheckerImageTracker::ImageDecodeQueue* direct_picture_checker_queue) {
  tiles_pending_direct_picture_handoff_.clear();
  bool freed_any_resource = false;
  ImageDecodeCache* cache = tile_manager_->image_controller_.cache();
  const bool allow_nothing = tile_manager_->global_state_.memory_limit_policy ==
                             TileMemoryLimitPolicy::ALLOW_NOTHING;

  for (auto& [tile_id, tile_ptr] : tile_manager_->tiles_) {
    Tile* tile = tile_ptr.get();
    const PictureLayerTiling* tiling = tile->tiling();
    if (!tiling) {
      continue;
    }
    const PictureLayerTilingClient* tiling_client = tiling->client();
    if (!tiling_client || !tiling_client->IsDirectPictureQuadModeEnabled()) {
      continue;
    }

    if (tiling->is_caching_in_texture()) {
      if (allow_nothing) {
        continue;
      }
      // Keep already-cached images on visible animating direct-mode tiles
      // pinned across the scroll animation so releasing locked_image_tasks_
      // after tile rasterization cannot evict visible thumbnails via the
      // persistent cache item cap and re-checker them on settle.
      const bool is_visible_animating_tile =
          cache && tiling_client->HasValidTilePriorities() &&
          tiling->resolution() == HIGH_RESOLUTION &&
          tiling->IsTileInVisibleOrPendingVisibleRect(tile) &&
          (tile_manager_->ShouldRasterOccludedTiles() ||
           tiling->IsTileUnoccludedOnCurrentTree(tile));
      if (is_visible_animating_tile && tiling->raster_source() &&
          tiling->raster_source()->GetDisplayItemList()) {
        const gfx::ContentColorUsage content_color_usage =
            tiling->raster_source()
                ->GetDisplayItemList()
                ->content_color_usage();
        const TargetColorParams target_color_params =
            tile_manager_->client_->GetTargetColorParams(content_color_usage);
        const WhichTree tree = tiling->tree();
        std::vector<const DrawImage*> images_in_tile =
            tiling_client->GetDiscardableImagesInRect(
                tile->enclosing_layer_rect());
        for (const auto* original_draw_image : images_in_tile) {
          const PaintImage& paint_image = original_draw_image->paint_image();
          if (paint_image.IsPaintWorklet()) {
            continue;
          }
          const size_t frame_index =
              tile_manager_->client_->GetFrameIndexForImage(paint_image, tree);
          DrawImage draw_image(*original_draw_image, tile->contents_scale_key(),
                               frame_index, target_color_params);
          if (!tile_manager_->checker_image_tracker_.ShouldCheckerImage(
                  draw_image, tree) &&
              cache->UseCacheForDrawImage(draw_image) &&
              cache->HasCachedImageForDraw(draw_image)) {
            out_direct_picture_images->push_back(std::move(draw_image));
          }
        }
      }
      continue;
    }

    TileDrawInfo& draw_info = tile->draw_info();
    if (!draw_info.has_resource() &&
        !tile->is_solid_color_analysis_performed() &&
        tile->use_picture_analysis() && kUseColorEstimator &&
        tiling->raster_source()) {
      tile->set_solid_color_analysis_performed(true);
      SkColor4f color = SkColors::kTransparent;
      constexpr int kMaxOpsToAnalyze = 5;
      if (tiling->raster_source()->PerformSolidColorAnalysis(
              tile->enclosing_layer_rect(), &color, kMaxOpsToAnalyze)) {
        draw_info.set_solid_color(color);
        tile_manager_->client_->NotifyTileStateChanged(tile);
        continue;
      }
    }

    if (draw_info.mode() == TileDrawInfo::SOLID_COLOR_MODE) {
      continue;
    }

    const bool is_visible_candidate =
        !allow_nothing && tiling_client->HasValidTilePriorities() &&
        tiling->resolution() == HIGH_RESOLUTION &&
        tiling->IsTileInVisibleOrPendingVisibleRect(tile) &&
        (tile_manager_->ShouldRasterOccludedTiles() ||
         tiling->IsTileUnoccludedOnCurrentTree(tile));

    if (!is_visible_candidate) {
      if (draw_info.has_resource()) {
        tile_manager_->FreeResourcesForTile(tile);
        freed_any_resource = true;
      }
      if (draw_info.mode() != TileDrawInfo::PICTURE_QUAD_MODE) {
        draw_info.set_use_picture_quad();
        tile_manager_->client_->NotifyTileStateChanged(tile,
                                                       /*update_damage=*/false);
      }
      continue;
    }

    bool all_direct_images_ready = true;
    if (tiling->raster_source() &&
        tiling->raster_source()->GetDisplayItemList()) {
      const gfx::ContentColorUsage content_color_usage =
          tiling->raster_source()->GetDisplayItemList()->content_color_usage();
      const TargetColorParams target_color_params =
          tile_manager_->client_->GetTargetColorParams(content_color_usage);
      const WhichTree tree = tiling->tree();
      const bool should_decode_checkered =
          tiling->ShouldDecodeCheckeredImagesForTile(tile);

      std::vector<const DrawImage*> images_in_tile =
          tiling_client->GetDiscardableImagesInRect(
              tile->enclosing_layer_rect());
      for (const auto* original_draw_image : images_in_tile) {
        const PaintImage& paint_image = original_draw_image->paint_image();
        if (paint_image.IsPaintWorklet()) {
          continue;
        }
        const size_t frame_index =
            tile_manager_->client_->GetFrameIndexForImage(paint_image, tree);
        DrawImage draw_image(*original_draw_image, tile->contents_scale_key(),
                             frame_index, target_color_params);
        if (tile_manager_->checker_image_tracker_.ShouldCheckerImage(draw_image,
                                                                     tree)) {
          if (draw_info.has_resource() && draw_info.IsReadyToDraw() &&
              !draw_info.is_checker_imaged()) {
            all_direct_images_ready = false;
          }
          if (should_decode_checkered) {
            direct_picture_checker_queue->emplace_back(
                draw_image.paint_image(),
                CheckerImageTracker::DecodeType::kRaster);
          }
        } else {
          if (cache && cache->UseCacheForDrawImage(draw_image) &&
              !cache->GetUploadedImageBindingForDirectPicture(draw_image)
                   .has_value()) {
            all_direct_images_ready = false;
          }
          out_direct_picture_images->push_back(std::move(draw_image));
        }
      }
    }

    if (draw_info.mode() != TileDrawInfo::PICTURE_QUAD_MODE) {
      if (draw_info.has_resource() && draw_info.IsReadyToDraw() &&
          !all_direct_images_ready) {
        tiles_pending_direct_picture_handoff_.insert(tile->id());
      } else {
        if (draw_info.has_resource()) {
          tile_manager_->FreeResourcesForTile(tile);
          freed_any_resource = true;
        }
        draw_info.set_use_picture_quad();
        tile_manager_->client_->NotifyTileStateChanged(tile);
      }
    }
  }

  return freed_any_resource;
}

std::vector<scoped_refptr<TileTask>>
DirectPictureTileCoordinator::ScheduleDirectPictureTasks(
    std::vector<DrawImage> new_direct_picture_images,
    TaskGraph* graph,
    size_t* priority,
    size_t* all_count,
    TileTask* all_done_task) {
  std::vector<scoped_refptr<TileTask>> new_direct_image_tasks;
  if (!new_direct_picture_images.empty()) {
    ImageDecodeCache::TracingInfo direct_tracing_info(
        tile_manager_->prepare_tiles_count_, TilePriority::NOW);
    bool has_at_raster_images = false;
    bool has_hardware_accelerated_jpeg_candidates = false;
    bool has_hardware_accelerated_webp_candidates = false;
    tile_manager_->image_controller_.ConvertImagesToTasks(
        &new_direct_picture_images, &new_direct_image_tasks,
        &has_at_raster_images, &has_hardware_accelerated_jpeg_candidates,
        &has_hardware_accelerated_webp_candidates, direct_tracing_info);
    tile_manager_->decoded_image_tracker_.OnImagesUsedInDraw(
        new_direct_picture_images);
  }
  tile_manager_->image_controller_.UnrefImages(direct_picture_locked_images_);
  direct_picture_locked_images_ = std::move(new_direct_picture_images);

  for (auto& task : new_direct_image_tasks) {
    if (!task || task->HasCompleted()) {
      continue;
    }
    auto decode_it =
        std::ranges::find(graph->nodes, task.get(), &TaskGraph::Node::task);
    if (decode_it != graph->nodes.end()) {
      if (!IsForegroundCategory(decode_it->category)) {
        decode_it->category = TASK_CATEGORY_FOREGROUND;
      }
      continue;
    }
    tile_manager_->InsertNodeForDecodeTask(task.get(), (*priority)++,
                                           /*use_foreground_category=*/true);
    (*all_count)++;
    graph->edges.emplace_back(task.get(), all_done_task);
  }

  bool any_pending_direct_upload =
      !new_direct_image_tasks.empty() ||
      !tiles_pending_direct_picture_handoff_.empty();
  if (!any_pending_direct_upload && tile_manager_->image_controller_.cache()) {
    for (const auto& draw_image : direct_picture_locked_images_) {
      if (tile_manager_->image_controller_.cache()
              ->HasPendingTransferCacheUpload(draw_image)) {
        any_pending_direct_upload = true;
        break;
      }
    }
  }
  has_pending_direct_picture_image_updates_ = any_pending_direct_upload;
  direct_picture_image_tasks_.swap(new_direct_image_tasks);
  return new_direct_image_tasks;
}

void DirectPictureTileCoordinator::OnDidFinishRunningAllTileTasks() {
  if (!has_pending_direct_picture_image_updates_) {
    return;
  }
  has_pending_direct_picture_image_updates_ = false;
  bool waiting_on_worker_gpu_commands = false;
  if (ImageDecodeCache* cache = tile_manager_->image_controller_.cache()) {
    for (const auto& draw_image : direct_picture_locked_images_) {
      if (cache->HasPendingTransferCacheUpload(draw_image)) {
        waiting_on_worker_gpu_commands = true;
        break;
      }
    }
  }
  if (waiting_on_worker_gpu_commands) {
    tile_manager_->client_->NotifyWhenWorkerRasterCommandsComplete(
        base::BindOnce(
            &DirectPictureTileCoordinator::OnDirectPictureImageUploadsCommitted,
            weak_factory_.GetWeakPtr()));
  } else {
    OnDirectPictureImageUploadsCommitted();
  }
}

void DirectPictureTileCoordinator::OnDirectPictureImageUploadsCommitted() {
  if (!tile_manager_->tile_task_manager_ || !tile_manager_->resource_pool_) {
    return;
  }
  bool transitioned_any_tile = false;
  bool freed_any_resource = false;
  ImageDecodeCache* cache = tile_manager_->image_controller_.cache();
  for (auto it = tiles_pending_direct_picture_handoff_.begin();
       it != tiles_pending_direct_picture_handoff_.end();) {
    auto found = tile_manager_->tiles_.find(*it);
    if (found == tile_manager_->tiles_.end()) {
      it = tiles_pending_direct_picture_handoff_.erase(it);
      continue;
    }
    Tile* tile = found->second.get();
    const PictureLayerTiling* tiling = tile->tiling();
    if (!tiling || tiling->is_caching_in_texture()) {
      it = tiles_pending_direct_picture_handoff_.erase(it);
      continue;
    }

    bool waiting_on_rechecker_or_upload = false;
    if (tile->draw_info().has_resource() && tile->draw_info().IsReadyToDraw() &&
        tiling->raster_source() &&
        tiling->raster_source()->GetDisplayItemList() && tiling->client()) {
      const gfx::ContentColorUsage content_color_usage =
          tiling->raster_source()->GetDisplayItemList()->content_color_usage();
      const TargetColorParams target_color_params =
          tile_manager_->client_->GetTargetColorParams(content_color_usage);
      const WhichTree tree = tiling->tree();
      std::vector<const DrawImage*> images_in_tile =
          tiling->client()->GetDiscardableImagesInRect(
              tile->enclosing_layer_rect());
      for (const auto* original_draw_image : images_in_tile) {
        const PaintImage& paint_image = original_draw_image->paint_image();
        if (paint_image.IsPaintWorklet()) {
          continue;
        }
        const size_t frame_index =
            tile_manager_->client_->GetFrameIndexForImage(paint_image, tree);
        DrawImage draw_image(*original_draw_image, tile->contents_scale_key(),
                             frame_index, target_color_params);
        if (tile_manager_->checker_image_tracker_.ShouldCheckerImage(draw_image,
                                                                     tree)) {
          if (!tile->draw_info().is_checker_imaged()) {
            waiting_on_rechecker_or_upload = true;
            break;
          }
        } else if (cache && cache->HasPendingTransferCacheUpload(draw_image)) {
          waiting_on_rechecker_or_upload = true;
          break;
        }
      }
    }

    if (waiting_on_rechecker_or_upload) {
      ++it;
      continue;
    }

    if (tile->draw_info().has_resource()) {
      tile_manager_->FreeResourcesForTile(tile);
      freed_any_resource = true;
    }
    if (tile->draw_info().mode() != TileDrawInfo::PICTURE_QUAD_MODE &&
        tile->draw_info().mode() != TileDrawInfo::SOLID_COLOR_MODE) {
      tile->draw_info().set_use_picture_quad();
      tile_manager_->client_->NotifyTileStateChanged(tile);
      transitioned_any_tile = true;
    }
    it = tiles_pending_direct_picture_handoff_.erase(it);
  }

  if (freed_any_resource) {
    tile_manager_->resource_pool_->EvictUnusedResources();
  }
  if (transitioned_any_tile || !direct_picture_locked_images_.empty()) {
    tile_manager_->client_->DidUpdateDirectPictureImages();
  }
}

}  // namespace cc::cobalt
