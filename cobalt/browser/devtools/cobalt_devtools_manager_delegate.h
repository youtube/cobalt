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

#ifndef COBALT_BROWSER_DEVTOOLS_COBALT_DEVTOOLS_MANAGER_DELEGATE_H_
#define COBALT_BROWSER_DEVTOOLS_COBALT_DEVTOOLS_MANAGER_DELEGATE_H_

#include <cstdint>
#include <vector>

#include "base/containers/circular_deque.h"
#include "base/containers/flat_set.h"
#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "cobalt/browser/devtools/log_forwarder.h"
#include "cobalt/shell/browser/shell_devtools_manager_delegate.h"

namespace crdtp {
class Dispatchable;
}  // namespace crdtp

namespace cobalt {

// Shows the lines that native code logs in the DevTools Console, by sending
// them as Log.entryAdded events to the clients that debug a page.
//
// This is off by default. It is controlled with the custom protocol command
// Cobalt.setNativeLogging({enabled: boolean}), or turned on at startup with
// --enable-devtools-native-logs. The setting applies to all clients. New
// clients first get the last kMaxBacklog lines.
class CobaltDevToolsManagerDelegate
    : public content::ShellDevToolsManagerDelegate {
 public:
  static constexpr size_t kMaxBacklog = 1000;

  explicit CobaltDevToolsManagerDelegate(
      content::BrowserContext* browser_context);
  ~CobaltDevToolsManagerDelegate() override;

  // content::DevToolsManagerDelegate implementation.
  void ClientDetached(
      content::DevToolsAgentHostClientChannel* channel) override;
  void HandleCommand(content::DevToolsAgentHostClientChannel* channel,
                     base::span<const uint8_t> message,
                     NotHandledCallback callback) override;

 private:
  void HandleSetNativeLogging(content::DevToolsAgentHostClientChannel* channel,
                              const crdtp::Dispatchable& command);
  void SetNativeLoggingEnabled(bool enabled);
  void OnLogEntries(std::vector<LogForwarder::Entry> entries, size_t dropped);
  void ReplayBacklog(content::DevToolsAgentHostClientChannel* channel);
  void ClearBacklog();

  // Clients that debug a page and enabled the Log domain.
  base::flat_set<raw_ptr<content::DevToolsAgentHostClientChannel>> log_clients_;
  // Serialized Log.entryAdded events.
  base::circular_deque<std::vector<uint8_t>> backlog_;
  size_t backlog_dropped_ = 0;

  base::WeakPtrFactory<CobaltDevToolsManagerDelegate> weak_ptr_factory_{this};
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_DEVTOOLS_COBALT_DEVTOOLS_MANAGER_DELEGATE_H_
