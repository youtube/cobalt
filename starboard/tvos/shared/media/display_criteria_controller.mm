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

#import "starboard/tvos/shared/media/display_criteria_controller.h"

#import <AVKit/AVKit.h>
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

#include "base/apple/foundation_util.h"
#include "starboard/common/check_op.h"
#include "starboard/common/log.h"

// Serves a one line HLS master playlist so that AVURLAsset can produce the
// AVDisplayCriteria for a given video range.
@interface SBAVAssetResourceLoaderDelegate
    : NSObject <AVAssetResourceLoaderDelegate> {
  NSString* content_;
}

- (instancetype)initWithVideoRange:(NSString*)video_range
                         frameRate:(int)frame_rate;

@end

@implementation SBAVAssetResourceLoaderDelegate

static NSString* kDummyMasterPlaylistUrl = @"cobalt://dummy_master.m3u8";

// Valid BANDWIDTH, VIDEO-RANGE, CODECS and FRAME-RATE are required for AVAsset
// to return a valid |preferredDisplayCriteria|. As long as these values are
// valid, they don't have any other effect on AVDisplayCriteria, so it's ok to
// use any valid value here.
static NSString* kDummyMasterPlaylistFormatString =
    @"#EXTM3U\n"
    @"#EXT-X-STREAM-INF:BANDWIDTH=29999999,VIDEO-RANGE=%@,CODECS=\"hvc1.2.4."
    @"L150.B0\",FRAME-RATE=%d\n"
    @"cobalt://dummy_video.m3u8r";

- (instancetype)initWithVideoRange:(NSString*)video_range
                         frameRate:(int)frame_rate {
  self = [super init];
  if (self) {
    content_ = [NSString stringWithFormat:kDummyMasterPlaylistFormatString,
                                          video_range, frame_rate];
  }
  return self;
}

- (BOOL)resourceLoader:(AVAssetResourceLoader*)resourceLoader
    shouldWaitForLoadingOfRequestedResource:
        (AVAssetResourceLoadingRequest*)loadingRequest {
  [loadingRequest.dataRequest
      respondWithData:[content_ dataUsingEncoding:NSUTF8StringEncoding]];
  [loadingRequest finishLoading];
  return YES;
}

@end

namespace starboard {
namespace {

// From Apple doc and our experiments, frame rate 1 is the default value and
// won't make tvOS change the refresh rate.
constexpr int kDisplayCriteriaDefaultFrameRate = 1;

enum class DisplayDynamicRange {
  kSdr,
  kPq,
  kHlg,
};

DisplayDynamicRange GetDynamicRange(SbMediaTransferId transfer_id) {
  switch (transfer_id) {
    case kSbMediaTransferIdBt709:
    case kSbMediaTransferIdUnspecified:
    case kSbMediaTransferIdSmpte170M:
    case kSbMediaTransferIdSmpte240M:
      return DisplayDynamicRange::kSdr;
    case kSbMediaTransferId10BitBt2020:
    case kSbMediaTransferId12BitBt2020:
    case kSbMediaTransferIdSmpteSt2084:
      return DisplayDynamicRange::kPq;
    case kSbMediaTransferIdAribStdB67:
      return DisplayDynamicRange::kHlg;
    case kSbMediaTransferIdLinear:
    case kSbMediaTransferIdGamma22:
    case kSbMediaTransferIdGamma24:
    case kSbMediaTransferIdGamma28:
    case kSbMediaTransferIdIec6196621:
    case kSbMediaTransferIdReserved0:
    case kSbMediaTransferIdReserved:
    case kSbMediaTransferIdCustom:
    case kSbMediaTransferIdUnknown:
    case kSbMediaTransferIdLog:
    case kSbMediaTransferIdLogSqrt:
    case kSbMediaTransferIdIec6196624:
    case kSbMediaTransferIdBt1361Ecg:
    case kSbMediaTransferIdSmpteSt2084NonHdr:
    case kSbMediaTransferIdSmpteSt4281:
      SB_NOTREACHED();
      break;
  }
  return DisplayDynamicRange::kSdr;
}

// The VIDEO-RANGE attribute of an HLS playlist, also used in logs.
const char* GetRangeName(DisplayDynamicRange range) {
  switch (range) {
    case DisplayDynamicRange::kSdr:
      return "SDR";
    case DisplayDynamicRange::kPq:
      return "PQ";
    case DisplayDynamicRange::kHlg:
      return "HLG";
  }
  SB_NOTREACHED();
  return "SDR";
}

UIWindow* GetPlatformWindow() {
  // This function calls UIKit code that may only be invoked from the UI thread.
  SB_DCHECK(NSThread.isMainThread);
  NSSet<UIScene*>* connected_scenes =
      UIApplication.sharedApplication.connectedScenes;
  if (connected_scenes.count == 0) {
    return nil;
  }
  // We don't expect multiple scenes on tvOS. This will assert if that
  // assumption is violated.
  SB_CHECK_EQ(connected_scenes.count, 1U);
  UIWindowScene* scene =
      base::apple::ObjCCastStrict<UIWindowScene>(connected_scenes.anyObject);
  return scene.keyWindow;
}

// How long the criteria are kept after the last player is released, so that
// the next player does not switch through the default mode. On device, the
// gap was at most about 1.2 s, from a video to another video's ad.
constexpr int64_t kClearDelayNs = 2'000 * NSEC_PER_MSEC;

struct Player {
  const void* id;
  DisplayDynamicRange range;
  AVDisplayCriteria* criteria;
};

struct State {
  // Guards |criteria_by_range|, written by PrepareDisplayCriteria() on player
  // threads and read on the main thread.
  std::mutex criteria_mutex;
  // One AVDisplayCriteria per range, shared by all players, so that setting
  // the same range again is a no-op.
  std::map<DisplayDynamicRange, AVDisplayCriteria*> criteria_by_range;

  // Main thread only. The players that covered the screen, oldest first.
  std::vector<Player> players;
  // Main thread only. Bumped each time the last player is released, so that a
  // delayed clear can tell whether a newer release has replaced it.
  int last_release_id = 0;
};

// Intentionally leaked: blocks on the main queue refer to it and may run at
// any time, including during shutdown.
State& GetState() {
  static State* state = new State();
  return *state;
}

AVDisplayCriteria* GetCriteria(DisplayDynamicRange range) {
  State& state = GetState();
  std::lock_guard<std::mutex> lock(state.criteria_mutex);
  auto it = state.criteria_by_range.find(range);
  return it == state.criteria_by_range.end() ? nil : it->second;
}

void SetCriteria(AVDisplayCriteria* criteria, const char* name) {
  SB_DCHECK(NSThread.isMainThread);
  AVDisplayManager* manager = GetPlatformWindow().avDisplayManager;
  if (!manager || manager.preferredDisplayCriteria == criteria) {
    return;
  }
  manager.preferredDisplayCriteria = criteria;
  SB_LOG(INFO) << "Display criteria: set to " << name << ", matching enabled "
               << (manager.isDisplayCriteriaMatchingEnabled ? "YES" : "NO")
               << ".";
}

void ApplyCriteria() {
  const std::vector<Player>& players = GetState().players;
  if (players.empty() || UIApplication.sharedApplication.applicationState ==
                             UIApplicationStateBackground) {
    SetCriteria(nil, "default");
    return;
  }
  SetCriteria(players.back().criteria, GetRangeName(players.back().range));
}

void ObserveAppStateOnce() {
  SB_DCHECK(NSThread.isMainThread);
  static bool observing = false;
  if (observing) {
    return;
  }
  observing = true;
  void (^on_app_state)(NSNotification*) = ^(NSNotification* notification) {
    SB_LOG(INFO) << "Display criteria: " << notification.name.UTF8String << ".";
    ApplyCriteria();
  };
  // DidEnterBackground rather than WillResignActive, which also fires for
  // overlays that do not leave the app. DidBecomeActive rather than
  // WillEnterForeground, which is posted while the app is still in the
  // background state.
  NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
  [center addObserverForName:UIApplicationDidEnterBackgroundNotification
                      object:nil
                       queue:NSOperationQueue.mainQueue
                  usingBlock:on_app_state];
  [center addObserverForName:UIApplicationDidBecomeActiveNotification
                      object:nil
                       queue:NSOperationQueue.mainQueue
                  usingBlock:on_app_state];
}

}  // namespace

void PrepareDisplayCriteria(SbMediaTransferId transfer_id) {
  const DisplayDynamicRange range = GetDynamicRange(transfer_id);
  if (GetCriteria(range)) {
    return;
  }
  if (NSThread.isMainThread) {
    SB_LOG(ERROR) << "Display criteria for " << GetRangeName(range)
                  << " not built: called on the main thread.";
    return;
  }

  NSURL* url = [NSURL URLWithString:kDummyMasterPlaylistUrl];
  // TODO: Support frame rate match if needed. Currently we use default value,
  // so that tvOS won't change display frame rate.
  // The resource loader holds its delegate weakly, so |delegate| must stay
  // alive until the criteria below are read.
  NS_VALID_UNTIL_END_OF_SCOPE SBAVAssetResourceLoaderDelegate* delegate =
      [[SBAVAssetResourceLoaderDelegate alloc]
          initWithVideoRange:@(GetRangeName(range))
                   frameRate:kDisplayCriteriaDefaultFrameRate];
  AVURLAsset* asset = [AVURLAsset assetWithURL:url];
  [asset.resourceLoader setDelegate:delegate queue:dispatch_get_main_queue()];
  // Note that any sync inquiry of AVAsset which may trigger resource loader
  // delegate cannot be performed on the resource loader's queue thread.
  // Otherwise, it will cause deadlock.
  AVDisplayCriteria* criteria = asset.preferredDisplayCriteria;
  if (!criteria) {
    SB_LOG(ERROR) << "Failed to build display criteria for "
                  << GetRangeName(range) << ".";
    return;
  }
  SB_LOG(INFO) << "Display criteria: built " << GetRangeName(range) << ".";
  // Not locked while building, which waits for the main thread.
  State& state = GetState();
  std::lock_guard<std::mutex> lock(state.criteria_mutex);
  state.criteria_by_range.emplace(range, criteria);
}

void AcquireDisplayCriteria(const void* player, SbMediaTransferId transfer_id) {
  SB_DCHECK(NSThread.isMainThread);
  const DisplayDynamicRange range = GetDynamicRange(transfer_id);
  AVDisplayCriteria* criteria = GetCriteria(range);
  if (!criteria) {
    SB_LOG(WARNING) << "Display criteria: player " << player
                    << " covers the screen, but no criteria were built for "
                    << GetRangeName(range) << ".";
    return;
  }
  SB_LOG(INFO) << "Display criteria: player " << player
               << " covers the screen with " << GetRangeName(range) << ".";
  ObserveAppStateOnce();
  State& state = GetState();
  state.players.push_back({player, range, criteria});
  ApplyCriteria();
}

void ReleaseDisplayCriteria(const void* player) {
  SB_DCHECK(NSThread.isMainThread);
  State& state = GetState();
  auto it = std::find_if(state.players.begin(), state.players.end(),
                         [player](const Player& p) { return p.id == player; });
  if (it == state.players.end()) {
    return;
  }
  SB_LOG(INFO) << "Display criteria: player " << player << " released.";
  state.players.erase(it);
  if (!state.players.empty()) {
    ApplyCriteria();
    return;
  }

  // That was the last player. Clear the criteria kClearDelayNs later, unless
  // a player acquires them or a newer release schedules its own clear.
  const int release_id = ++state.last_release_id;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kClearDelayNs),
                 dispatch_get_main_queue(), ^{
                   if (GetState().players.empty() &&
                       GetState().last_release_id == release_id) {
                     SetCriteria(nil, "default");
                   }
                 });
}

}  // namespace starboard
