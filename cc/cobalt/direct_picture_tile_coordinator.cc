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
#include <bit>
#include <optional>
#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/numerics/safe_conversions.h"
#include "cc/paint/cobalt_in_process_image_registry.h"
#include "cc/paint/display_item_list.h"
#include "cc/raster/raster_source.h"
#include "cc/raster/task_category.h"
#include "cc/resources/resource_pool.h"
#include "cc/tiles/image_decode_cache.h"
#include "cc/tiles/picture_layer_tiling.h"
#include "cc/tiles/picture_layer_tiling_set.h"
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
  failed_direct_upload_ids_.clear();
  pending_updated_direct_images_.clear();
  verified_resident_generation_ = 0;
  verified_resident_images_.clear();
  has_pending_direct_picture_image_updates_ = false;
  weak_factory_.InvalidateWeakPtrs();
}

void DirectPictureTileCoordinator::CleanUp() {
  ClearLockedImagesAndPendingHandoffs();
  direct_picture_image_tasks_.clear();
}

void DirectPictureTileCoordinator::OnTileCreated(const Tile* tile) {
  if (!tile || !tile->tiling() || !tile->tiling()->client() ||
      !tile->tiling()->client()->IsDirectPictureQuadModeEnabled()) {
    return;
  }
  direct_mode_tiles_.insert(tile->id());
}

void DirectPictureTileCoordinator::OnTileReleased(Tile::Id tile_id) {
  direct_mode_tiles_.erase(tile_id);
  tiles_pending_direct_picture_handoff_.erase(tile_id);
}

void DirectPictureTileCoordinator::TrackDirectPictureTilingSet(
    const PictureLayerTilingSet* tiling_set) {
  if (!tiling_set) {
    return;
  }
  for (size_t i = 0; i < tiling_set->num_tilings(); ++i) {
    const PictureLayerTiling* tiling = tiling_set->tiling_at(i);
    if (!tiling || !tiling->client() ||
        !tiling->client()->IsDirectPictureQuadModeEnabled()) {
      continue;
    }
    tiling->ForEachTile([&](const Tile* tile) {
      if (tile) {
        direct_mode_tiles_.insert(tile->id());
      }
    });
  }
}

bool DirectPictureTileCoordinator::IsUploadPending(
    const ImageDecodeCache* cache,
    const DrawImage& draw_image,
    uint32_t* out_upload_id) const {
  if (!cache) {
    return false;
  }
  std::optional<uint32_t> upload_id =
      cache->GetPendingTransferCacheUploadId(draw_image);
  if (!upload_id.has_value() ||
      failed_direct_upload_ids_.contains(*upload_id)) {
    return false;
  }
  if (out_upload_id) {
    *out_upload_id = *upload_id;
  }
  return true;
}

bool DirectPictureTileCoordinator::IsImageCachedForAnimatingTile(
    const ImageDecodeCache* cache,
    const DrawImage& draw_image,
    uint64_t eviction_generation,
    size_t frame_index) {
  const ResidentImageKey key{
      draw_image.paint_image().stable_id(),
      base::saturated_cast<uint32_t>(frame_index),
      std::bit_cast<uint32_t>(draw_image.scale().width()),
      std::bit_cast<uint32_t>(draw_image.scale().height()),
      static_cast<uint8_t>(draw_image.filter_quality()),
  };
  if (eviction_generation != 0) {
    if (eviction_generation != verified_resident_generation_) {
      verified_resident_images_.clear();
      verified_resident_generation_ = eviction_generation;
    } else if (verified_resident_images_.contains(key)) {
      return true;
    }
  }
  if (!cache->HasCachedImageForDraw(draw_image)) {
    return false;
  }
  if (eviction_generation != 0) {
    verified_resident_images_.insert(key);
  }
  return true;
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
  const uint64_t eviction_generation =
      cache ? cache->GetCacheEvictionGeneration() : 0;
  if (eviction_generation == 0 && !verified_resident_images_.empty()) {
    verified_resident_images_.clear();
    verified_resident_generation_ = 0;
  }
  const bool allow_nothing = tile_manager_->global_state_.memory_limit_policy ==
                             TileMemoryLimitPolicy::ALLOW_NOTHING;

  for (auto tile_it = direct_mode_tiles_.begin();
       tile_it != direct_mode_tiles_.end();) {
    auto found_tile = tile_manager_->tiles_.find(*tile_it);
    if (found_tile == tile_manager_->tiles_.end()) {
      tile_it = direct_mode_tiles_.erase(tile_it);
      continue;
    }
    Tile* tile = found_tile->second.get();
    const PictureLayerTiling* tiling = tile->tiling();
    if (!tiling || !tiling->client() ||
        !tiling->client()->IsDirectPictureQuadModeEnabled()) {
      tile_it = direct_mode_tiles_.erase(tile_it);
      continue;
    }
    ++tile_it;
    const PictureLayerTilingClient* tiling_client = tiling->client();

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
              IsImageCachedForAnimatingTile(cache, draw_image,
                                            eviction_generation, frame_index)) {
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
        tile_manager_->FreeAndEvictResourcesForTile(tile);
        freed_any_resource = true;
      }
      if (draw_info.mode() != TileDrawInfo::PICTURE_QUAD_MODE) {
        draw_info.set_use_picture_quad();
        tile_manager_->client_->NotifyTileStateChanged(tile,
                                                       /*update_damage=*/false);
      }
      continue;
    }

    const bool needs_handoff_readiness_check =
        draw_info.mode() != TileDrawInfo::PICTURE_QUAD_MODE &&
        draw_info.has_resource() && draw_info.IsReadyToDraw();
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
          if (needs_handoff_readiness_check && all_direct_images_ready &&
              cache && cache->UseCacheForDrawImage(draw_image) &&
              !cache->GetUploadedImageBindingForDirectPicture(draw_image)
                   .has_value()) {
            all_direct_images_ready = false;
          }
          out_direct_picture_images->push_back(std::move(draw_image));
        }
      }
    }

    if (draw_info.mode() != TileDrawInfo::PICTURE_QUAD_MODE) {
      if (needs_handoff_readiness_check && !all_direct_images_ready) {
        tiles_pending_direct_picture_handoff_.insert(tile->id());
      } else {
        if (draw_info.has_resource()) {
          tile_manager_->FreeAndEvictResourcesForTile(tile);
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
  PaintImageIdFlatSet previously_locked_ids;
  if (!direct_picture_locked_images_.empty()) {
    std::vector<PaintImage::Id> prev_ids;
    prev_ids.reserve(direct_picture_locked_images_.size());
    for (const auto& image : direct_picture_locked_images_) {
      prev_ids.push_back(image.paint_image().stable_id());
    }
    previously_locked_ids = PaintImageIdFlatSet(std::move(prev_ids));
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
  ImageDecodeCache* cache = tile_manager_->image_controller_.cache();
  if (!failed_direct_upload_ids_.empty()) {
    std::vector<uint32_t> active_failed_ids;
    if (cache) {
      for (const auto& draw_image : direct_picture_locked_images_) {
        std::optional<uint32_t> upload_id =
            cache->GetPendingTransferCacheUploadId(draw_image);
        if (upload_id.has_value() &&
            failed_direct_upload_ids_.contains(*upload_id)) {
          active_failed_ids.push_back(*upload_id);
        }
      }
    }
    failed_direct_upload_ids_ =
        base::flat_set<uint32_t>(std::move(active_failed_ids));
  }
  if (cache) {
    for (const auto& draw_image : direct_picture_locked_images_) {
      const bool pending_upload = IsUploadPending(cache, draw_image);
      if (pending_upload) {
        any_pending_direct_upload = true;
      }
      if (pending_upload || !previously_locked_ids.contains(
                                draw_image.paint_image().stable_id())) {
        pending_updated_direct_images_.insert(
            draw_image.paint_image().stable_id());
      }
    }
  }
  // Scheduling cancels the previous completion callback. If that callback had
  // not run, its images may be uploaded but unreported, so keep them pending.
  const bool has_unreported_images =
      has_pending_direct_picture_image_updates_ &&
      !direct_picture_locked_images_.empty();
  has_pending_direct_picture_image_updates_ =
      any_pending_direct_upload || has_unreported_images;
  if (!has_pending_direct_picture_image_updates_) {
    pending_updated_direct_images_.clear();
  }
  direct_picture_image_tasks_.swap(new_direct_image_tasks);
  return new_direct_image_tasks;
}

void DirectPictureTileCoordinator::OnDidFinishRunningAllTileTasks() {
  if (!has_pending_direct_picture_image_updates_) {
    return;
  }
  has_pending_direct_picture_image_updates_ = false;
  // Uploads can overlap, so each callback owns the images it reports. An
  // earlier callback must not consume images whose upload is still in flight.
  PaintImageIdFlatSet updated_images =
      std::exchange(pending_updated_direct_images_, {});
  std::vector<uint32_t> pending_upload_ids;
  if (ImageDecodeCache* cache = tile_manager_->image_controller_.cache()) {
    for (const auto& draw_image : direct_picture_locked_images_) {
      uint32_t upload_id = 0;
      if (IsUploadPending(cache, draw_image, &upload_id)) {
        pending_upload_ids.push_back(upload_id);
      }
    }
  }
  if (!pending_upload_ids.empty()) {
    tile_manager_->client_->NotifyWhenWorkerRasterCommandsComplete(
        base::BindOnce(
            &DirectPictureTileCoordinator::OnDirectPictureImageUploadsCommitted,
            weak_factory_.GetWeakPtr(), std::move(pending_upload_ids),
            std::move(updated_images), /*waited_on_sync_token=*/true));
  } else {
    OnDirectPictureImageUploadsCommitted(/*awaited_upload_ids=*/{},
                                         std::move(updated_images),
                                         /*waited_on_sync_token=*/false);
  }
}

void DirectPictureTileCoordinator::OnDirectPictureImageUploadsCommitted(
    std::vector<uint32_t> awaited_upload_ids,
    PaintImageIdFlatSet updated_images,
    bool waited_on_sync_token) {
  if (!tile_manager_->tile_task_manager_ || !tile_manager_->resource_pool_) {
    return;
  }
  if (waited_on_sync_token && !awaited_upload_ids.empty()) {
    const auto& registry = CobaltInProcessImageRegistry::GetInstance();
    if (registry.IsActive()) {
      for (uint32_t upload_id : awaited_upload_ids) {
        if (!registry.Contains(upload_id)) {
          failed_direct_upload_ids_.insert(upload_id);
        }
      }
    }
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
        } else if (IsUploadPending(cache, draw_image)) {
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
      tile_manager_->FreeAndEvictResourcesForTile(tile);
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
    tile_manager_->FlushDirectPictureEvictedResources();
  }
  if (transitioned_any_tile || !updated_images.empty()) {
    tile_manager_->client_->DidUpdateDirectPictureImages(updated_images);
  }
}

}  // namespace cc::cobalt
