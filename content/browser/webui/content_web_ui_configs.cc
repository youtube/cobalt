// Copyright 2022 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "content/browser/webui/content_web_ui_configs.h"

#include <memory>

<<<<<<< HEAD
=======
// clang-format off
// In Cobalt, we gate Privacy Sandbox WebUIs (like Attribution Reporting).
// Gating these includes breaks the transitive include chain that previously
// provided `buildflag.h` and `build_config.h` for the platform checks below.
// We include them explicitly here to ensure they are defined.
// TODO: If Privacy Sandbox is removed upstream, this custom gating and these
// includes should be ignored/removed during rebase.
#include "build/build_config.h"
#include "build/buildflag.h"
// clang-format on

#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
#include "content/browser/attribution_reporting/attribution_internals_ui.h"
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
#include "content/browser/gpu/gpu_internals_ui.h"
#include "content/browser/indexed_db/indexed_db_internals_ui.h"
#include "content/browser/media/media_internals_ui.h"
#include "content/browser/metrics/histograms_internals_ui.h"
#include "content/browser/network/network_errors_listing_ui.h"
<<<<<<< HEAD
=======
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
#include "content/browser/private_aggregation/private_aggregation_internals_ui.h"
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
#include "content/browser/process_internals/process_internals_ui.h"
#include "content/browser/quota/quota_internals_ui.h"
#include "content/browser/service_worker/service_worker_internals_ui.h"
#include "content/browser/ukm_internals_ui.h"
#include "content/browser/webrtc/webrtc_internals_ui.h"
#include "content/public/browser/webui_config_map.h"

#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_IOS)
#include "content/browser/tracing/traces_internals/traces_internals_ui.h"
#include "content/browser/tracing/tracing_ui.h"
#endif

#if BUILDFLAG(ENABLE_VR)
#include "content/browser/xr/webxr_internals/webxr_internals_ui.h"
#endif

namespace content {

void RegisterContentWebUIConfigs() {
  auto& map = WebUIConfigMap::GetInstance();
<<<<<<< HEAD
=======
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
  map.AddWebUIConfig(std::make_unique<AttributionInternalsUIConfig>());
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
  map.AddWebUIConfig(std::make_unique<GpuInternalsUIConfig>());
  map.AddWebUIConfig(
      std::make_unique<indexed_db::IndexedDBInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<MediaInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<HistogramsInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<NetworkErrorsListingUIConfig>());
<<<<<<< HEAD
=======
#if BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
  map.AddWebUIConfig(std::make_unique<PrivateAggregationInternalsUIConfig>());
#endif  // BUILDFLAG(ENABLE_PRIVACY_SANDBOX_APIS) && CHROMIUM_MILESTONE_LE_153
>>>>>>> parent of 369bb6ec627 (CONFLICTED Chromium Cherry pick: Revert Cobalt.)
  map.AddWebUIConfig(std::make_unique<ProcessInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<QuotaInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<ServiceWorkerInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<UkmInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<WebRTCInternalsUIConfig>());

#if BUILDFLAG(ENABLE_VR)
  map.AddWebUIConfig(std::make_unique<WebXrInternalsUIConfig>());
#endif

#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_IOS) && !BUILDFLAG(IS_FUCHSIA)
  map.AddWebUIConfig(std::make_unique<TracesInternalsUIConfig>());
  map.AddWebUIConfig(std::make_unique<TracesInternalsLegacyUIConfig>());
  map.AddWebUIConfig(std::make_unique<TracingUIConfig>());
#endif
}

}  // namespace content
