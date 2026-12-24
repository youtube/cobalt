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

#include <memory>
#include <optional>

#include "base/test/scoped_feature_list.h"
#include "build/build_config.h"
#include "cobalt/browser/cobalt_browser_interface_binders.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/h5vcc_updater/public/mojom/h5vcc_updater.mojom.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/navigation_simulator.h"
#include "content/public/test/test_renderer_host.h"
#include "content/test/test_web_contents.h"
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

class H5vccUpdaterBinderTest : public content::ShellTestBase {
 protected:
  void SetUp() override {
    content::ShellTestBase::SetUp();
    content::WebContents::CreateParams create_params(browser_context());
    web_contents_.reset(content::TestWebContents::Create(create_params));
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

  content::RenderFrameHost* AppendFrame(content::RenderFrameHost* parent,
                                        const GURL& url) {
    content::RenderFrameHost* frame =
        content::RenderFrameHostTester::For(parent)->AppendChild("frame");
    return content::NavigationSimulator::NavigateAndCommitFromDocument(url,
                                                                       frame);
  }

  template <typename Interface>
  bool IsBound(content::RenderFrameHost* render_frame_host) {
    mojo::BinderMapWithContext<content::RenderFrameHost*> binder_map;
    PopulateCobaltFrameBinders(std::nullopt, render_frame_host, &binder_map);

    mojo::Remote<Interface> remote;
    mojo::GenericPendingReceiver receiver(remote.BindNewPipeAndPassReceiver());
    // The interface stays registered so BrowserInterfaceBroker is not closed.
    EXPECT_TRUE(binder_map.TryBind(render_frame_host, &receiver));
    remote.FlushForTesting();
    return remote.is_connected();
  }

  std::unique_ptr<content::WebContents> web_contents_;
};

TEST_F(H5vccUpdaterBinderTest, PrimaryMainFrame) {
  EXPECT_TRUE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(main_frame()));
#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  EXPECT_FALSE(
      IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(main_frame()));
#else
  EXPECT_TRUE(
      IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(main_frame()));
#endif
}

TEST_F(H5vccUpdaterBinderTest, SameOriginSubframe) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), GURL(kSameOriginUrl));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(frame));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
  EXPECT_TRUE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(main_frame()));
}

TEST_F(H5vccUpdaterBinderTest, CrossOriginSubframe) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), GURL(kCrossOriginUrl));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(frame));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
}

TEST_F(H5vccUpdaterBinderTest, NestedSubframe) {
  content::RenderFrameHost* child =
      AppendFrame(main_frame(), GURL(kSameOriginUrl));
  content::RenderFrameHost* grandchild =
      AppendFrame(child, GURL(kSameOriginUrl));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(grandchild));
  EXPECT_FALSE(
      IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(grandchild));
}

TEST_F(H5vccUpdaterBinderTest, OpaqueOriginSubframe) {
  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), GURL("data:text/html,frame"));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(frame));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
}

TEST_F(H5vccUpdaterBinderTest, InitialEmptyDocumentSubframe) {
  content::RenderFrameHost* frame =
      content::RenderFrameHostTester::For(main_frame())->AppendChild("frame");
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(frame));
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
}

TEST_F(H5vccUpdaterBinderTest, FeatureDisabledAllowsSubframe) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(features::kCobaltUpdaterMainFrameOnly);

  content::RenderFrameHost* frame =
      AppendFrame(main_frame(), GURL(kCrossOriginUrl));
  EXPECT_TRUE(IsBound<h5vcc_updater::mojom::H5vccUpdater>(frame));
#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  EXPECT_FALSE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
#else
  EXPECT_TRUE(IsBound<h5vcc_updater::mojom::H5vccUpdaterSideloading>(frame));
#endif
}

}  // namespace
}  // namespace cobalt
