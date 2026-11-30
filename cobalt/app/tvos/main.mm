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

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "base/apple/foundation_util.h"
#include "base/at_exit.h"
#include "base/base_switches.h"
#include "base/command_line.h"
#include "base/strings/sys_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "cobalt/app/cobalt_main_delegate.h"
#include "cobalt/app/cobalt_switch_defaults.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "cobalt/browser/h5vcc_runtime/deep_link_manager.h"
#include "cobalt/browser/tvos/plist_info.h"
#include "cobalt/shell/browser/shell.h"
#include "components/crash/core/app/crashpad.h"
#include "content/public/app/content_main.h"
#include "content/public/app/content_main_runner.h"
#include "content/public/browser/render_view_host.h"
#include "content/public/browser/render_widget_host.h"
#include "net/base/apple/url_conversions.h"
#include "starboard/common/command_line.h"
#include "starboard/tvos/shared/application_darwin.h"

static int g_argc = 0;
static const char** g_argv = nullptr;

@interface CobaltAppSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end

static bool RouteHasHDMIOutput(AVAudioSessionRouteDescription* route) {
  for (AVAudioSessionPortDescription* output in route.outputs) {
    if ([output.portType isEqualToString:AVAudioSessionPortHDMI]) {
      return true;
    }
  }
  return false;
}

@implementation CobaltAppSceneDelegate {
  // Observer for AVAudioSessionRouteChangeNotification, used to detect HDMI
  // being unplugged/plugged. tvOS has no dedicated HDMI connection API, and
  // unplugging HDMI only makes the scene inactive (not background), so without
  // this the page would only receive blur/focus.
  id _audioRouteObserver;
  // Whether the page has been frozen via SetPageFrozen(true).
  BOOL _pageFrozen;
}

- (void)dealloc {
  if (_audioRouteObserver) {
    [[NSNotificationCenter defaultCenter] removeObserver:_audioRouteObserver];
  }
}

// Hides and freezes the page, triggering `document.onfreeze` in JavaScript.
- (void)freezePage {
  if (_pageFrozen) {
    return;
  }
  content::WebContents* web_contents = [self getWebContents];
  // A visible page is never frozen, so it must be hidden first.
  web_contents->UpdateWebContentsVisibility(content::Visibility::HIDDEN);
  web_contents->SetPageFrozen(true);
  _pageFrozen = YES;
}

// Unfreezes and shows the page, triggering `document.onresume` in JavaScript.
- (void)resumePage {
  content::WebContents* web_contents = [self getWebContents];
  // A visible page is automatically unfrozen and it should not call
  // `SetPageFrozen`.
  if (_pageFrozen &&
      web_contents->GetVisibility() != content::Visibility::VISIBLE) {
    web_contents->SetPageFrozen(false);
  }
  _pageFrozen = NO;
  // Explicitly update visibility when the scene becomes visible, even though
  // WebContents is initially created with `Visibility::VISIBLE`.
  // See `WebContentsImpl::UpdateWebContentsVisibility`.
  web_contents->UpdateWebContentsVisibility(content::Visibility::VISIBLE);
}

- (void)onAudioRouteChanged:(NSNotification*)notification {
  // Only handle HDMI changes while in foreground (active or inactive; HDMI
  // being plugged back in is reported while the scene is still inactive). In
  // background the page is already frozen by sceneDidEnterBackground and
  // sceneWillEnterForeground resumes it. HDMI also drops when the device goes
  // to sleep, and notifications queued while suspended can be delivered late.
  // A nil (deallocated) or unattached scene is ignored as well.
  UIWindowScene* scene = [self getWindowScene];
  const UISceneActivationState state =
      scene ? scene.activationState : UISceneActivationStateUnattached;
  if (state != UISceneActivationStateForegroundActive &&
      state != UISceneActivationStateForegroundInactive) {
    return;
  }

  const auto reason = static_cast<AVAudioSessionRouteChangeReason>(
      [notification.userInfo[AVAudioSessionRouteChangeReasonKey]
          unsignedIntegerValue]);
  AVAudioSessionRouteDescription* previous_route =
      notification.userInfo[AVAudioSessionRouteChangePreviousRouteKey];
  AVAudioSessionRouteDescription* current_route =
      [AVAudioSession sharedInstance].currentRoute;
  const bool had_hdmi = RouteHasHDMIOutput(previous_route);
  const bool has_hdmi = RouteHasHDMIOutput(current_route);
  LOG(INFO) << "Audio route changed: reason=" << reason
            << ", had_hdmi=" << had_hdmi << ", has_hdmi=" << has_hdmi;

  // Only react to the HDMI device itself disappearing. Other route changes
  // (e.g. switching output to an AirPlay speaker) also remove HDMI from the
  // route, but with a different reason, and must not freeze the page.
  if (reason == AVAudioSessionRouteChangeReasonOldDeviceUnavailable &&
      had_hdmi && !has_hdmi) {
    LOG(INFO) << "HDMI unplugged; freezing the page.";
    // Blur before freezing so the page sees blur -> hidden -> freeze, the
    // same order as going to background. The route change arrives before
    // sceneWillResignActive, whose own Blur() is then a no-op.
    content::WebContents* web_contents = [self getWebContents];
    web_contents->GetRenderViewHost()->GetWidget()->Blur();
    [self freezePage];
  } else if (!had_hdmi && has_hdmi && _pageFrozen) {
    // The reason is not checked here: HDMI reappearing has been observed with
    // both NewDeviceAvailable and Unknown. Since route changes are only handled
    // in foreground, where only an HDMI unplug freezes the page, `_pageFrozen`
    // means the page was frozen by an HDMI unplug. Checking it also ignores
    // HDMI reappearing when the page was not frozen, e.g. a late notification
    // after sceneWillEnterForeground already resumed it.
    LOG(INFO) << "HDMI plugged; resuming the page.";
    [self resumePage];
  }
}

- (content::WebContents*)getWebContents {
  CHECK_EQ(1u, content::Shell::windows().size());
  return content::Shell::windows()[0]->web_contents();
}

// Returns the scene attached to the Shell's window in willConnectToSession, or
// nil if there is none. `windowScene` is weak, so it becomes nil once the scene
// is deallocated.
- (UIWindowScene*)getWindowScene {
  CHECK_EQ(1u, content::Shell::windows().size());
  return content::Shell::windows()[0]->window().Get().windowScene;
}

- (void)handleDeepLink:(NSSet<UIOpenURLContext*>*)URLContexts {
  // URLContexts can contain multiple items, but since DeepLinkManager
  // handles one link at a time, only a single context is used.
  UIOpenURLContext* context = URLContexts.anyObject;
  if (!context) {
    return;
  }
  NSURL* url = context.URL;
  if (!url) {
    return;
  }

  GURL parsedURL = net::GURLWithNSURL(url);

  if (!parsedURL.is_valid() || parsedURL.scheme().length() == 0) {
    return;
  }

  cobalt::browser::DeepLinkManager::GetInstance()->OnDeepLink(parsedURL.spec());
}

- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)connectionOptions {
  CHECK_EQ(1u, content::Shell::windows().size());
  UIWindow* window = content::Shell::windows()[0]->window().Get();

  // The rootViewController must be added after a windowScene is set
  // so stash it in a temp variable and then reattach it. If we don't
  // do this the safe area gets screwed up on orientation changes.
  UIViewController* controller = window.rootViewController;
  window.rootViewController = nil;
  window.windowScene = (UIWindowScene*)scene;
  window.rootViewController = controller;
  [window makeKeyAndVisible];

  // The notification is posted on a secondary thread, so deliver it on the
  // main queue where WebContents can be accessed.
  __weak CobaltAppSceneDelegate* weakSelf = self;
  _audioRouteObserver = [[NSNotificationCenter defaultCenter]
      addObserverForName:AVAudioSessionRouteChangeNotification
                  object:nil
                   queue:[NSOperationQueue mainQueue]
              usingBlock:^(NSNotification* notification) {
                [weakSelf onAudioRouteChanged:notification];
              }];

  // Handle deep link when the app is launched (cold start). The URL is
  // delivered via connectionOptions.
  [self handleDeepLink:connectionOptions.URLContexts];
}

- (void)scene:(UIScene*)scene
    openURLContexts:(NSSet<UIOpenURLContext*>*)URLContexts {
  // Handle deep link when the app is already running. (Cold start links are
  // handled in willConnectToSession.)
  [self handleDeepLink:URLContexts];
}

- (void)sceneWillEnterForeground:(UIScene*)scene {
  [self resumePage];
}

- (void)sceneDidBecomeActive:(UIScene*)scene {
  // Triggering the processing of Crashpad intermediate dumps and the uploading
  // of fully processed dumps only needs to happen once. Do it from another
  // thread because processing the intermediate dumps is a blocking operation.
  static dispatch_once_t once_token;
  dispatch_once(&once_token, ^{
    base::ThreadPool::PostTask(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
        base::BindOnce([]() {
          ::crash_reporter::ProcessIntermediateDumps();
          ::crash_reporter::StartProcessingPendingReports();
        }));
  });

  content::WebContents* web_contents = [self getWebContents];
  web_contents->GetRenderViewHost()->GetWidget()->Focus();
}

- (void)sceneWillResignActive:(UIScene*)scene {
  content::WebContents* web_contents = [self getWebContents];
  web_contents->GetRenderViewHost()->GetWidget()->Blur();
}

- (void)sceneDidEnterBackground:(UIScene*)scene {
  [self freezePage];
  if (auto* client = cobalt::CobaltContentBrowserClient::Get()) {
    client->FlushHttpCacheIndex();
  }
}
@end

@interface CobaltAppDelegate : UIResponder <UIApplicationDelegate> {
 @private
  std::unique_ptr<content::ContentMainRunner> _mainRunner;
  std::unique_ptr<cobalt::CobaltMainDelegate> _mainDelegate;
  std::unique_ptr<starboard::ApplicationDarwin> _starboardApplication;
}
@end

@implementation CobaltAppDelegate

- (UISceneConfiguration*)application:(UIApplication*)application
    configurationForConnectingSceneSession:
        (UISceneSession*)connectingSceneSession
                                   options:(UISceneConnectionOptions*)options {
  UISceneConfiguration* configuration =
      [[UISceneConfiguration alloc] initWithName:nil
                                     sessionRole:connectingSceneSession.role];
  configuration.delegateClass = CobaltAppSceneDelegate.class;
  return configuration;
}

- (BOOL)application:(UIApplication*)application
    willFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
  base::CommandLine original_cmd_line(g_argc, g_argv);
  if (!original_cmd_line.HasSwitch(cobalt::switches::kInitialURL)) {
    const auto plistUrl = cobalt::GetValueFromPlistAsString("YTApplicationURL");
    if (plistUrl.has_value()) {
      original_cmd_line.AppendSwitchNative(cobalt::switches::kInitialURL,
                                           *plistUrl);
    }
  }

  const cobalt::CommandLinePreprocessor cobalt_cmd_line(original_cmd_line);
  const base::CommandLine::StringVector& processed_argv =
      cobalt_cmd_line.argv();

  // Initialize ApplicationDarwin before the content layer. This is required to
  // enable audio playback via the audio sink, initialize PlaybackCapabilities,
  // and set a valid command line, all of which are essential for proper
  // operation of the Starboard media renderer.
  _starboardApplication = std::make_unique<starboard::ApplicationDarwin>(
      std::make_unique<starboard::CommandLine>(processed_argv));

  // content::ContentMainParams::argv uses regular char** for `argv`, so perform
  // a type conversion here. Note that even though `char_argv` is dependent on
  // the function-scoped `processed_argv`, content::RunContentProcess() copies
  // the data by creating its own base::CommandLine instance.
  std::vector<const char*> char_argv;
  std::ranges::transform(processed_argv, std::back_inserter(char_argv),
                         [](const std::string& arg) { return arg.c_str(); });

  // This is read back as a base::TimeTicks (see
  // PerformanceExtensions::getAppStartupTimeStamp()), so it must be on the
  // same clock. starboard::CurrentMonotonicTime() isn't on Apple platforms:
  // it keeps counting while the device sleeps, but base::TimeTicks doesn't.
  const int64_t startup_time_in_us =
      base::TimeTicks::Now().since_origin().InMicroseconds();

  _mainDelegate =
      std::make_unique<cobalt::CobaltMainDelegate>(startup_time_in_us);
  _mainRunner = content::ContentMainRunner::Create();
  content::ContentMainParams params(_mainDelegate.get());
  params.argc = char_argv.size();
  params.argv = char_argv.data();
  content::RunContentProcess(std::move(params), _mainRunner.get());

  return YES;
}

- (BOOL)application:(UIApplication*)application
    didFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
  return YES;
}

- (void)applicationWillTerminate:(UIApplication*)application {
}

- (BOOL)application:(UIApplication*)application
    shouldSaveSecureApplicationState:(NSCoder*)coder {
  return YES;
}

- (BOOL)application:(UIApplication*)application
    shouldRestoreSecureApplicationState:(NSCoder*)coder {
  // TODO(crbug.com/710329): Make this value configurable in the settings.
  return YES;
}

@end

int main(int argc, const char** argv) {
  // Create this here since it's needed to start the crash handler.
  base::AtExitManager at_exit;

  // Even though it is possible to just use `[[NSProcessInfo processInfo]
  // arguments]` later to get the same data, this is simpler since there is no
  // need to convert the data from an NSArray<NSString*>*.
  g_argc = argc;
  g_argv = argv;

  @autoreleasepool {
    return UIApplicationMain(argc, const_cast<char**>(argv), nil,
                             NSStringFromClass([CobaltAppDelegate class]));
  }
}
