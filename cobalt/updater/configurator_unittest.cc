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

#include "cobalt/updater/configurator.h"

#include <optional>
#include <vector>

#include "base/command_line.h"
#include "base/memory/scoped_refptr.h"
#include "base/test/scoped_command_line.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "cobalt/browser/features.h"
#include "cobalt/build/configs/buildflags.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cobalt {
namespace updater {
namespace {

constexpr char kProductionUpdateUrl[] =
    "https://tools.google.com/service/update2/json";
constexpr char kUseQAUpdateServerSwitch[] = "use_qa_update_server";

class ConfiguratorCupSigningTest : public testing::TestWithParam<bool> {
 protected:
  ConfiguratorCupSigningTest() {
    // The feature list is set up before the task environment starts its
    // threads.
    feature_list_.InitWithFeatureState(features::kCobaltUpdaterCupSigning,
                                       IsCupSigningFeatureEnabled());
    task_environment_.emplace();
  }

  bool IsCupSigningFeatureEnabled() const { return GetParam(); }

  scoped_refptr<Configurator> CreateConfigurator() {
    return base::MakeRefCounted<Configurator>(nullptr, "test-user-agent");
  }

  base::test::ScopedFeatureList feature_list_;
  std::optional<base::test::TaskEnvironment> task_environment_;
  base::test::ScopedCommandLine scoped_command_line_;
};

TEST_P(ConfiguratorCupSigningTest, ProductionUpdateServer) {
  auto configurator = CreateConfigurator();

  ASSERT_EQ(configurator->UpdateUrl(),
            std::vector<GURL>{GURL(kProductionUpdateUrl)});
  EXPECT_EQ(configurator->EnabledCupSigning(), IsCupSigningFeatureEnabled());
}

TEST_P(ConfiguratorCupSigningTest, QAUpdateServerIsNeverSigned) {
  scoped_command_line_.GetProcessCommandLine()->AppendSwitch(
      kUseQAUpdateServerSwitch);
  auto configurator = CreateConfigurator();

  ASSERT_NE(configurator->UpdateUrl(),
            std::vector<GURL>{GURL(kProductionUpdateUrl)});
  EXPECT_FALSE(configurator->EnabledCupSigning());
}

TEST_P(ConfiguratorCupSigningTest, SideloadingUpdateServer) {
  auto configurator = CreateConfigurator();
  configurator->SetAllowSelfSignedPackages(true);
  configurator->SetUpdateServerUrl("https://example.com/update");

#if BUILDFLAG(COBALT_IS_RELEASE_BUILD)
  // Release builds ignore the sideloading update server.
  ASSERT_EQ(configurator->UpdateUrl(),
            std::vector<GURL>{GURL(kProductionUpdateUrl)});
  EXPECT_EQ(configurator->EnabledCupSigning(), IsCupSigningFeatureEnabled());
#else
  ASSERT_EQ(configurator->UpdateUrl(),
            std::vector<GURL>{GURL("https://example.com/update")});
  EXPECT_FALSE(configurator->EnabledCupSigning());
#endif  // BUILDFLAG(COBALT_IS_RELEASE_BUILD)
}

TEST_P(ConfiguratorCupSigningTest, SideloadingUpdateServerNeedsSelfSigned) {
  auto configurator = CreateConfigurator();
  configurator->SetUpdateServerUrl("https://example.com/update");

  // The sideloading update server is only used with self-signed packages.
  ASSERT_EQ(configurator->UpdateUrl(),
            std::vector<GURL>{GURL(kProductionUpdateUrl)});
  EXPECT_EQ(configurator->EnabledCupSigning(), IsCupSigningFeatureEnabled());
}

INSTANTIATE_TEST_SUITE_P(All, ConfiguratorCupSigningTest, testing::Bool());

}  // namespace
}  // namespace updater
}  // namespace cobalt
