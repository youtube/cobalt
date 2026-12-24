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

#include "cobalt/browser/cobalt_browser_interface_binders.h"

#include <memory>
#include <optional>
#include <string>

#include "base/test/scoped_feature_list.h"
#include "cobalt/browser/crash_annotator/public/mojom/crash_annotator.mojom.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/h5vcc_accessibility/public/mojom/h5vcc_accessibility.mojom.h"
#include "cobalt/browser/h5vcc_experiments/public/mojom/h5vcc_experiments.mojom.h"
#include "cobalt/browser/h5vcc_memory/public/mojom/h5vcc_memory.mojom.h"
#include "cobalt/browser/h5vcc_metrics/public/mojom/h5vcc_metrics.mojom.h"
#include "cobalt/browser/h5vcc_native_stability/public/mojom/h5vcc_native_stability.mojom.h"
#include "cobalt/browser/h5vcc_platform_service/public/mojom/h5vcc_platform_service.mojom.h"
#include "cobalt/browser/h5vcc_runtime/public/mojom/h5vcc_runtime.mojom.h"
#include "cobalt/browser/h5vcc_settings/public/mojom/h5vcc_settings.mojom.h"
#include "cobalt/browser/h5vcc_storage/public/mojom/h5vcc_storage.mojom.h"
#include "cobalt/browser/h5vcc_system/public/mojom/h5vcc_system.mojom.h"
#include "cobalt/browser/performance/public/mojom/performance.mojom.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/navigation_simulator.h"
#include "content/public/test/test_renderer_host.h"
#include "content/public/test/web_contents_tester.h"
#include "mojo/public/cpp/bindings/binder_map.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cobalt {
namespace {

constexpr char kMainFrameUrl[] = "https://www.example.com/";
constexpr char kSameOriginUrl[] = "https://www.example.com/frame.html";
constexpr char kCrossOriginUrl[] = "https://other.example.org/frame.html";
// Same site as the main frame, but a different origin.
constexpr char kSameSiteUrl[] = "https://frame.example.com/frame.html";

class CobaltBrowserInterfaceBindersTest : public content::ShellTestBase {
 protected:
  void SetUp() override {
    content::ShellTestBase::SetUp();
    web_contents_ = content::WebContentsTester::CreateTestWebContents(
        browser_context(), /*instance=*/nullptr);
    content::NavigationSimulator::NavigateAndCommitFromBrowser(
        web_contents_.get(), GURL(kMainFrameUrl));
  }

  void TearDown() override {
    web_contents_.reset();
    content::ShellTestBase::TearDown();
  }

  content::RenderFrameHost* main_frame() {
    return web_contents_->GetPrimaryMainFrame();
  }

  // Appends a frame named `name` to `parent` and navigates it to `url`.
  content::RenderFrameHost* AppendFrame(content::RenderFrameHost* parent,
                                        const std::string& name,
                                        const GURL& url) {
    content::RenderFrameHost* frame =
        content::RenderFrameHostTester::For(parent)->AppendChild(name);
    return content::NavigationSimulator::NavigateAndCommitFromDocument(url,
                                                                       frame);
  }

  // Whether a request for `Interface` from `render_frame_host` is bound, as
  // opposed to dropped.
  template <typename Interface>
  bool IsBound(content::RenderFrameHost* render_frame_host) {
    mojo::BinderMapWithContext<content::RenderFrameHost*> binder_map;
    PopulateCobaltFrameBinders(std::nullopt, render_frame_host, &binder_map);

    mojo::Remote<Interface> remote;
    mojo::GenericPendingReceiver receiver(remote.BindNewPipeAndPassReceiver());
    // The interface is registered for every frame.
    EXPECT_TRUE(binder_map.TryBind(render_frame_host, &receiver));
    remote.FlushForTesting();
    return remote.is_connected();
  }

  // Whether the requests of `render_frame_host` for the Cobalt-specific
  // interfaces are bound.
  bool AreCobaltInterfacesBound(content::RenderFrameHost* render_frame_host) {
    const bool experiments =
        IsBound<h5vcc_experiments::mojom::H5vccExperiments>(render_frame_host);
    const bool platform_service =
        IsBound<h5vcc_platform_service::mojom::H5vccPlatformServiceManager>(
            render_frame_host);
    EXPECT_EQ(experiments, platform_service);
    EXPECT_EQ(experiments, MayUseCobaltInterfaces(render_frame_host));
    return experiments;
  }

  template <typename Interface>
  void ExpectDropped(content::RenderFrameHost* render_frame_host) {
    EXPECT_FALSE(IsBound<Interface>(render_frame_host)) << Interface::Name_;
  }

  template <typename... Interfaces>
  void ExpectAllDropped(content::RenderFrameHost* render_frame_host) {
    (ExpectDropped<Interfaces>(render_frame_host), ...);
  }

  std::unique_ptr<content::WebContents> web_contents_;
};

TEST_F(CobaltBrowserInterfaceBindersTest, MainFrame) {
  EXPECT_TRUE(AreCobaltInterfacesBound(main_frame()));
}

TEST_F(CobaltBrowserInterfaceBindersTest, MainFrameAfterNavigation) {
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      web_contents_.get(), GURL(kCrossOriginUrl));
  EXPECT_TRUE(AreCobaltInterfacesBound(main_frame()));
}

TEST_F(CobaltBrowserInterfaceBindersTest, SameOriginFrame) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL(kSameOriginUrl));
  EXPECT_TRUE(AreCobaltInterfacesBound(frame));
}

// A frame that hasn't navigated yet has the origin of its parent.
TEST_F(CobaltBrowserInterfaceBindersTest, InitialEmptyDocumentFrame) {
  content::RenderFrameHost* frame =
      content::RenderFrameHostTester::For(main_frame())->AppendChild("frame");
  EXPECT_TRUE(AreCobaltInterfacesBound(frame));
}

TEST_F(CobaltBrowserInterfaceBindersTest, CrossOriginFrame) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL(kCrossOriginUrl));
  EXPECT_FALSE(AreCobaltInterfacesBound(frame));
  // The main frame isn't affected.
  EXPECT_TRUE(AreCobaltInterfacesBound(main_frame()));
}

// Every first-party-gated Cobalt Mojo interface is dropped, whether or not the
// platform supports it (H5vccUpdater and H5vccUpdaterSideloading are gated
// separately).
TEST_F(CobaltBrowserInterfaceBindersTest, CrossOriginFrameInterfaces) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL(kCrossOriginUrl));
  ExpectAllDropped<
      crash_annotator::mojom::CrashAnnotator,
      h5vcc_accessibility::mojom::H5vccAccessibilityBrowser,
      h5vcc_experiments::mojom::H5vccExperiments,
      h5vcc_memory::mojom::H5vccMemory, h5vcc_metrics::mojom::H5vccMetrics,
      h5vcc_native_stability::mojom::H5vccNativeStability,
      h5vcc_platform_service::mojom::H5vccPlatformServiceManager,
      h5vcc_runtime::mojom::H5vccRuntime, h5vcc_settings::mojom::H5vccSettings,
      h5vcc_storage::mojom::H5vccStorage, h5vcc_system::mojom::H5vccSystem,
      performance::mojom::CobaltPerformance>(frame);
}

TEST_F(CobaltBrowserInterfaceBindersTest, SameSiteCrossOriginFrame) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL(kSameSiteUrl));
  EXPECT_FALSE(AreCobaltInterfacesBound(frame));
}

TEST_F(CobaltBrowserInterfaceBindersTest, OpaqueOriginFrame) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL("data:text/html,frame"));
  EXPECT_FALSE(AreCobaltInterfacesBound(frame));
}

TEST_F(CobaltBrowserInterfaceBindersTest, NestedFrames) {
  content::RenderFrameHost* cross_origin_frame =
      AppendFrame(main_frame(), "frame", GURL(kCrossOriginUrl));
  // Same-origin with its parent, but not with the main frame.
  content::RenderFrameHost* nested_cross_origin_frame =
      AppendFrame(cross_origin_frame, "nested1", GURL(kCrossOriginUrl));
  // Same-origin with the main frame, but not with its parent.
  content::RenderFrameHost* nested_same_origin_frame =
      AppendFrame(cross_origin_frame, "nested2", GURL(kSameOriginUrl));

  EXPECT_FALSE(AreCobaltInterfacesBound(nested_cross_origin_frame));
  EXPECT_TRUE(AreCobaltInterfacesBound(nested_same_origin_frame));
}

TEST_F(CobaltBrowserInterfaceBindersTest, CrossOriginFrameWithFeatureDisabled) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(
      features::kCobaltFirstPartyFrameInterfaces);

  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), "frame", GURL(kCrossOriginUrl));
  EXPECT_TRUE(AreCobaltInterfacesBound(frame));
}

}  // namespace
}  // namespace cobalt
