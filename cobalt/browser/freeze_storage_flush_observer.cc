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

#include "cobalt/browser/freeze_storage_flush_observer.h"

#include "base/functional/callback_helpers.h"
#include "cobalt/browser/cobalt_content_browser_client.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"

namespace cobalt {

// static
FreezeStorageFlushObserver* FreezeStorageFlushObserver::GetInstance() {
  static base::NoDestructor<FreezeStorageFlushObserver> instance;
  return instance.get();
}

FreezeStorageFlushObserver::FreezeStorageFlushObserver() = default;
FreezeStorageFlushObserver::~FreezeStorageFlushObserver() = default;

void FreezeStorageFlushObserver::FreezeAndFlush(
    CobaltContentBrowserClient* client,
    content::WebContents* web_contents) {
  if (!content::BrowserThread::CurrentlyOn(content::BrowserThread::UI)) {
    return;
  }
  if (!client) {
    return;
  }
  if (!web_contents || web_contents->IsBeingDestroyed() ||
      web_contents->GetVisibility() == content::Visibility::VISIBLE) {
    FlushClient(client);
    return;
  }
  client_ = client;
  pending_web_contents_ = web_contents;
  Observe(web_contents);
  if (!observing_) {
    CobaltLifecycleManager::GetInstance()->AddObserver(this);
    observing_ = true;
  }
  CobaltLifecycleManager::GetInstance()->StartWaitingForAck(
      web_contents, PendingAck::kFreeze);
  web_contents->SetPageFrozen(true);
}

void FreezeStorageFlushObserver::OnAllFramesVisible(
    content::WebContents* web_contents) {}

void FreezeStorageFlushObserver::OnAllFramesFrozen(
    content::WebContents* web_contents) {
  if (web_contents != pending_web_contents_) {
    return;
  }
  FlushAndReset();
}

void FreezeStorageFlushObserver::WebContentsDestroyed() {
  FlushAndReset();
}

void FreezeStorageFlushObserver::SetFlushCallbackForTesting(
    base::RepeatingClosure callback) {
  flush_callback_for_testing_ = std::move(callback);
}

void FreezeStorageFlushObserver::ResetForTesting() {
  client_ = nullptr;
  pending_web_contents_ = nullptr;
  Observe(nullptr);
  if (observing_) {
    CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
    observing_ = false;
  }
  flush_callback_for_testing_.Reset();
}

void FreezeStorageFlushObserver::FlushAndReset() {
  CobaltContentBrowserClient* client = client_;
  client_ = nullptr;
  pending_web_contents_ = nullptr;
  Observe(nullptr);
  if (observing_) {
    CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
    observing_ = false;
  }
  if (client) {
    FlushClient(client);
  }
}

void FreezeStorageFlushObserver::FlushClient(
    CobaltContentBrowserClient* client) {
  client->FlushCookiesAndLocalStorage(base::DoNothing());
  if (flush_callback_for_testing_) {
    flush_callback_for_testing_.Run();
  }
}

}  // namespace cobalt
