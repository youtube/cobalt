// Copyright 2021 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#ifndef CONTENT_BROWSER_DEVTOOLS_FRAME_AUTO_ATTACHER_H_
#define CONTENT_BROWSER_DEVTOOLS_FRAME_AUTO_ATTACHER_H_

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "content/browser/devtools/protocol/target_auto_attacher.h"
#include "content/browser/devtools/service_worker_devtools_manager.h"
<<<<<<< HEAD
=======
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
#include "content/browser/devtools/shared_storage_worklet_devtools_manager.h"
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
#include "content/browser/interest_group/debuggable_auction_worklet_tracker.h"
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153

namespace content {

class DevToolsRendererChannel;
class FrameTree;
class NavigationRequest;
class RenderFrameHostImpl;
class ServiceWorkerDevToolsAgentHost;

class FrameAutoAttacher : public protocol::RendererAutoAttacherBase,
<<<<<<< HEAD
                          public ServiceWorkerDevToolsManager::Observer,
                          public DebuggableAuctionWorkletTracker::Observer {
=======
                          public ServiceWorkerDevToolsManager::Observer
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
                          , public DebuggableAuctionWorkletTracker::Observer,
                          public SharedStorageWorkletDevToolsManager::Observer
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
{
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
 public:
  explicit FrameAutoAttacher(DevToolsRendererChannel* renderer_channel);
  ~FrameAutoAttacher() override;

  void SetRenderFrameHost(RenderFrameHostImpl* render_frame_host);
  void DidFinishNavigation(NavigationRequest* navigation_request);
  void AutoAttachToPage(FrameTree* frame_tree, bool wait_for_debugger_on_start);

 protected:
  // Base overrides.
  void UpdateAutoAttach(base::OnceClosure callback) override;

  // ServiceWorkerDevToolsManager::Observer implementation.
  void WorkerCreated(ServiceWorkerDevToolsAgentHost* host,
                     bool* should_pause_on_start) override;
  void WorkerDestroyed(ServiceWorkerDevToolsAgentHost* host) override;

#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
  // DebuggableAuctionWorkletTracker::Observer implementation.
  void AuctionWorkletCreated(DebuggableAuctionWorklet* worklet,
                             bool& should_pause_on_start) override;

<<<<<<< HEAD
=======
  // SharedStorageWorkletDevToolsManager::Observer implementation.
  void SharedStorageWorkletCreated(SharedStorageWorkletDevToolsAgentHost* host,
                                   bool& should_pause_on_start) override;
  void SharedStorageWorkletDestroyed(
      SharedStorageWorkletDevToolsAgentHost* host) override;
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)

  void ReattachServiceWorkers();
  void UpdateFrames();

 private:
  raw_ptr<RenderFrameHostImpl> render_frame_host_ = nullptr;
  base::ScopedObservation<ServiceWorkerDevToolsManager, FrameAutoAttacher>
      service_worker_devtools_manager_observation_{this};
<<<<<<< HEAD
=======
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
  base::ScopedObservation<SharedStorageWorkletDevToolsManager,
                          FrameAutoAttacher>
      shared_storage_worklet_devtools_manager_observation_{this};
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
  base::ScopedObservation<DebuggableAuctionWorkletTracker, FrameAutoAttacher>
      debuggable_auction_worklet_worklet_devtools_manager_observation_{this};
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
};

}  // namespace content

#endif  // CONTENT_BROWSER_DEVTOOLS_FRAME_AUTO_ATTACHER_H_
