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

#ifndef COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINKS_H_
#define COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINKS_H_

namespace content {
class NavigationThrottleRegistry;
}  // namespace content

namespace cobalt {

// If kCobaltOutboundDeepLinks is enabled, adds the
// //components/navigation_interception throttle that lets
// //components/external_intents handle outbound deep links (Chrome Android
// Intents, market://) for this navigation.
void MaybeAddOutboundDeepLinkThrottle(
    content::NavigationThrottleRegistry& registry);

}  // namespace cobalt

#endif  // COBALT_BROWSER_ANDROID_OUTBOUND_DEEP_LINKS_H_
