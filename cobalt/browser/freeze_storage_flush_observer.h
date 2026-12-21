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

#ifndef COBALT_BROWSER_FREEZE_STORAGE_FLUSH_OBSERVER_H_
#define COBALT_BROWSER_FREEZE_STORAGE_FLUSH_OBSERVER_H_

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "content/public/browser/web_contents_observer.h"

namespace content {
class WebContents;
}  // namespace content

namespace cobalt {

class CobaltContentBrowserClient;

// Coordinates freezing a WebContents and flushing cookies and localStorage
// once all frames acknowledge the freeze (or immediately if the WebContents is
// missing, being destroyed, or still visible).
class FreezeStorageFlushObserver : public CobaltLifecycleManagerObserver,
                                   public content::WebContentsObserver {
 public:
  static FreezeStorageFlushObserver* GetInstance();

  FreezeStorageFlushObserver(const FreezeStorageFlushObserver&) = delete;
  FreezeStorageFlushObserver& operator=(const FreezeStorageFlushObserver&) =
      delete;

  void FreezeAndFlush(CobaltContentBrowserClient* client,
                      content::WebContents* web_contents);

  // CobaltLifecycleManagerObserver:
  void OnAllFramesVisible(content::WebContents* web_contents) override;
  void OnAllFramesFrozen(content::WebContents* web_contents) override;

  // content::WebContentsObserver:
  void WebContentsDestroyed() override;

  bool is_observing() const { return observing_; }
  content::WebContents* pending_web_contents() const {
    return pending_web_contents_;
  }

  void SetFlushCallbackForTesting(base::RepeatingClosure callback);
  void ResetForTesting();

 private:
  friend class base::NoDestructor<FreezeStorageFlushObserver>;
  FreezeStorageFlushObserver();
  ~FreezeStorageFlushObserver() override;

  void FlushAndReset();
  void FlushClient(CobaltContentBrowserClient* client);

  raw_ptr<CobaltContentBrowserClient> client_ = nullptr;
  raw_ptr<content::WebContents> pending_web_contents_ = nullptr;
  bool observing_ = false;
  base::RepeatingClosure flush_callback_for_testing_;
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_FREEZE_STORAGE_FLUSH_OBSERVER_H_
