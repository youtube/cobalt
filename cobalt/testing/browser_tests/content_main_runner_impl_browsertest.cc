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

#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "build/build_config.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "cobalt/testing/browser_tests/content_browser_test_shell_main_delegate.h"
#include "content/public/app/content_main_delegate.h"
#include "content/public/browser/content_browser_client.h"
#include "content/public/common/content_client.h"
#include "content/public/common/main_function_params.h"
#include "content/public/gpu/content_gpu_client.h"
#include "content/public/renderer/content_renderer_client.h"
#include "content/public/test/browser_test.h"
#include "content/public/utility/content_utility_client.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/abseil-cpp/absl/functional/overload.h"

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_IOS_TVOS)
#include "base/metrics/field_trial.h"
#include "base/task/current_thread.h"
#include "base/test/test_suite.h"
#include "components/discardable_memory/service/discardable_shared_memory_manager.h"
#include "content/public/browser/browser_main_runner.h"
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) ||
        // BUILDFLAG(IS_IOS_TVOS)

namespace variations {
class VariationsIdsProvider;
}

namespace content {

namespace {

using ::testing::_;
using ::testing::AtMost;
using ::testing::DoAll;
using ::testing::Invoke;
using ::testing::Return;
using InvokedIn = ContentMainDelegate::InvokedIn;
using VariationsIdsProvider = variations::VariationsIdsProvider;

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_IOS_TVOS)
constexpr char kVerifyCommandLinePreservedSwitch[] =
    "cobalt-verify-command-line-preserved-on-teardown";
bool g_verified_leaked_teardown = false;
const base::FeatureList* g_expected_feature_list_after_test_end = nullptr;
const base::FieldTrialList* g_expected_field_trial_list_after_test_end =
    nullptr;
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) ||
        // BUILDFLAG(IS_IOS_TVOS)

// Mocks only the cross-platform methods of ContentMainDelegate. Also calls the
// parent implementation of each method, since the test setup may depend on it.
class MockContentMainDelegate : public ContentBrowserTestShellMainDelegate {
 public:
  using Super = ContentBrowserTestShellMainDelegate;

  MOCK_METHOD(std::optional<int>, MockBasicStartupComplete, ());
  std::optional<int> BasicStartupComplete() override {
    std::optional<int> result = MockBasicStartupComplete();
    // Check for early exit code.
    if (result.has_value()) {
      return result;
    }
    return Super::BasicStartupComplete();
  }

  MOCK_METHOD(void, MockPreSandboxStartup, ());
  void PreSandboxStartup() override {
    MockPreSandboxStartup();
    Super::PreSandboxStartup();
  }

  MOCK_METHOD(void, MockSandboxInitialized, (const std::string&));
  void SandboxInitialized(const std::string& process_type) override {
    MockSandboxInitialized(process_type);
    Super::SandboxInitialized(process_type);
  }

  // The return value of RunProcess is platform-dependent and the startup
  // sequence depends heavily on it, so don't allow it to be mocked.
  MOCK_METHOD(void, MockRunProcess, (const std::string&, MainFunctionParams));
  std::variant<int, MainFunctionParams> RunProcess(
      const std::string& process_type,
      MainFunctionParams main_function_params) override {
    // MainFunctionParams is move-only so pass a dummy to the mock.
    MainFunctionParams dummy_main_function_params(
        base::CommandLine::ForCurrentProcess());
    MockRunProcess(process_type, std::move(dummy_main_function_params));
    return Super::RunProcess(process_type, std::move(main_function_params));
  }

  MOCK_METHOD(void, MockProcessExiting, (const std::string&));
  void ProcessExiting(const std::string& process_type) override {
    MockProcessExiting(process_type);
    Super::ProcessExiting(process_type);
  }

  // The return value of ShouldLockSchemeRegistry is dangerous to override so
  // don't allow it to be mocked.
  MOCK_METHOD(void, MockShouldLockSchemeRegistry, ());
  bool ShouldLockSchemeRegistry() override {
    MockShouldLockSchemeRegistry();
    return Super::ShouldLockSchemeRegistry();
  }

  MOCK_METHOD(std::optional<int>, MockPreBrowserMain, ());
  std::optional<int> PreBrowserMain() override {
    std::optional<int> result = MockPreBrowserMain();
    // Check for early exit code.
    if (result.has_value()) {
      return result;
    }
    return Super::PreBrowserMain();
  }

  // No need to call the parent delegate for these methods since they have no
  // side effects.
  MOCK_METHOD(bool, ShouldCreateFeatureList, (InvokedIn), (override));
  MOCK_METHOD(bool, ShouldInitializeMojo, (InvokedIn), (override));

  MOCK_METHOD(VariationsIdsProvider*, MockCreateVariationsIdsProvider, ());
  VariationsIdsProvider* CreateVariationsIdsProvider() override {
    VariationsIdsProvider* result = MockCreateVariationsIdsProvider();
    if (result) {
      return result;
    }
    return Super::CreateVariationsIdsProvider();
  }

  MOCK_METHOD(std::optional<int>, MockPostEarlyInitialization, (InvokedIn));
  std::optional<int> PostEarlyInitialization(InvokedIn invoked_in) override {
    std::optional<int> result = MockPostEarlyInitialization(invoked_in);
    // Check for early exit code.
    if (result.has_value()) {
      return result;
    }
    return Super::PostEarlyInitialization(invoked_in);
  }

  MOCK_METHOD(ContentClient*, MockCreateContentClient, ());
  ContentClient* CreateContentClient() override {
    ContentClient* result = MockCreateContentClient();
    if (result) {
      return result;
    }
    return Super::CreateContentClient();
  }

  MOCK_METHOD(ContentBrowserClient*, MockCreateContentBrowserClient, ());
  ContentBrowserClient* CreateContentBrowserClient() override {
    ContentBrowserClient* result = MockCreateContentBrowserClient();
    if (result) {
      return result;
    }
    return Super::CreateContentBrowserClient();
  }

  MOCK_METHOD(ContentGpuClient*, MockCreateContentGpuClient, ());
  ContentGpuClient* CreateContentGpuClient() override {
    ContentGpuClient* result = MockCreateContentGpuClient();
    if (result) {
      return result;
    }
    return Super::CreateContentGpuClient();
  }

  MOCK_METHOD(ContentRendererClient*, MockCreateContentRendererClient, ());
  ContentRendererClient* CreateContentRendererClient() override {
    ContentRendererClient* result = MockCreateContentRendererClient();
    if (result) {
      return result;
    }
    return Super::CreateContentRendererClient();
  }

  MOCK_METHOD(ContentUtilityClient*, MockCreateContentUtilityClient, ());
  ContentUtilityClient* CreateContentUtilityClient() override {
    ContentUtilityClient* result = MockCreateContentUtilityClient();
    if (result) {
      return result;
    }
    return Super::CreateContentUtilityClient();
  }
};

MATCHER_P(InvokedInMatcher, process_type, "") {
  // `arg` is an std::variant. Return true if the type held by the variant is
  // correct for `process_type` (empty means the browser process).
  return std::visit(absl::Overload{
                        [&](ContentMainDelegate::InvokedInBrowserProcess) {
                          return process_type.empty();
                        },
                        [&](ContentMainDelegate::InvokedInChildProcess) {
                          return !process_type.empty();
                        },
                    },
                    arg);
}

// Tests that methods of ContentMainDelegate are called in the expected order.
class ContentMainRunnerImplBrowserTest : public ContentBrowserTest {
 protected:
  using Self = ContentMainRunnerImplBrowserTest;
  using Super = ContentBrowserTest;

#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_IOS_TVOS)
  void SetUpCommandLine(base::CommandLine* command_line) override {
    Super::SetUpCommandLine(command_line);
    ASSERT_FALSE(command_line->HasSwitch(kVerifyCommandLinePreservedSwitch));
    command_line->AppendSwitch(kVerifyCommandLinePreservedSwitch);
  }

  // Runs after ~BrowserTestBase(), FeatureListScopedToEachTest::OnTestEnd(),
  // and ResetCommandLineBetweenTests::OnTestEnd() to cover the single-test
  // browser teardown path on Android, Starboard, and tvOS where leaked
  // background browser threads remain alive until process exit.
  static void TearDownTestSuite() {
    if (!g_verified_leaked_teardown) {
      return;
    }
    g_verified_leaked_teardown = false;
    EXPECT_NE(discardable_memory::DiscardableSharedMemoryManager::Get(),
              nullptr);
    EXPECT_EQ(base::FeatureList::GetInstance(),
              g_expected_feature_list_after_test_end);
    EXPECT_EQ(base::FieldTrialList::GetInstance(),
              g_expected_field_trial_list_after_test_end);
    EXPECT_TRUE(base::CommandLine::ForCurrentProcess()->HasSwitch(
        kVerifyCommandLinePreservedSwitch));
  }
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) ||
        // BUILDFLAG(IS_IOS_TVOS)

  void SetUp() override {
    // Empty process name means the browser process.
    const std::string kBrowserProcessType = "";

    // These methods may or may not be called, depending on configuration.
    EXPECT_CALL(*mock_delegate_, MockBasicStartupComplete())
        .Times(AtMost(1))
        .WillRepeatedly(DoAll(Invoke(this, &Self::TestBasicStartupComplete),
                              Return(std::nullopt)));

    EXPECT_CALL(*mock_delegate_, MockCreateVariationsIdsProvider())
        .Times(AtMost(1));
    // CreateContentClient() is only called if GetContentClient() returns null.
    EXPECT_CALL(*mock_delegate_, MockPreSandboxStartup()).Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockSandboxInitialized(kBrowserProcessType))
        .Times(AtMost(1));

    // ContentBrowserTestShellMainDelegate calls these internally, so allow
    // extra calls to them out of sequence.
    EXPECT_CALL(*mock_delegate_, ShouldCreateFeatureList(_))
        .WillRepeatedly(Return(true));
    EXPECT_CALL(*mock_delegate_, ShouldInitializeMojo(_))
        .WillRepeatedly(Return(true));

    // Expect the following entry points to be called, in order.
    //
    // BrowserTestBase::SetUp() calls ContentMain(), which instantiates a
    // ContentMainRunnerImpl, which calls the entry points in
    // ContentMainDelegate. So test expectations must be installed before
    // calling the inherited SetUp().
    EXPECT_CALL(*mock_delegate_, MockPreBrowserMain())
        .Times(AtMost(1))
        .WillRepeatedly(Return(std::nullopt));

    EXPECT_CALL(*mock_delegate_, MockPostEarlyInitialization(
                                     InvokedInMatcher(kBrowserProcessType)))
        .Times(AtMost(1))
        .WillRepeatedly(DoAll(Invoke(this, &Self::TestPostEarlyInitialization),
                              Return(std::nullopt)));
    EXPECT_CALL(*mock_delegate_, MockRunProcess(kBrowserProcessType, _))
        .Times(AtMost(1));
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_STARBOARD) && \
    !BUILDFLAG(IS_IOS_TVOS)
    // Android, Starboard, and tvOS never call ProcessExiting, since they leak
    // their ContentMainRunner and ProcessExiting is called from the destructor.
    EXPECT_CALL(*mock_delegate_, MockProcessExiting(kBrowserProcessType))
        .Times(AtMost(1));
#endif

    // This will call ContentMain(), which should satisfy the expectations
    // above.
    EXPECT_CALL(*mock_delegate_, MockShouldLockSchemeRegistry())
        .Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockCreateContentClient()).Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockCreateContentBrowserClient())
        .Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockCreateContentGpuClient()).Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockCreateContentRendererClient())
        .Times(AtMost(1));
    EXPECT_CALL(*mock_delegate_, MockCreateContentUtilityClient())
        .Times(AtMost(1));

    Super::SetUp();
  }

  void TearDown() override {
    ::testing::Mock::VerifyAndClearExpectations(mock_delegate_.get());
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) || BUILDFLAG(IS_IOS_TVOS)
    // Covers the Android, Starboard, and tvOS browser-test teardown path where
    // ShellMainDelegate leaks BrowserMainRunner and background browser threads
    // remain active after the test body finishes, verifying that
    // BrowserTaskExecutor, DiscardableSharedMemoryManager, FeatureList, and
    // FieldTrialList remain alive and post-test global teardown is disabled
    // until process exit.
    EXPECT_FALSE(BrowserMainRunner::ExitedMainMessageLoop());
    EXPECT_NE(discardable_memory::DiscardableSharedMemoryManager::Get(),
              nullptr);
    EXPECT_TRUE(base::CurrentUIThread::IsSet());
    EXPECT_NE(base::FeatureList::GetInstance(), nullptr);
    EXPECT_NE(base::FieldTrialList::GetInstance(), nullptr);
    EXPECT_TRUE(base::TestSuite::ShouldSkipGlobalTeardownForLeakedThreads());
    g_expected_feature_list_after_test_end = base::FeatureList::GetInstance();
    g_expected_field_trial_list_after_test_end =
        base::FieldTrialList::GetInstance();
    g_verified_leaked_teardown = true;
#endif  // BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_STARBOARD) ||
        // BUILDFLAG(IS_IOS_TVOS)
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_IOS) || BUILDFLAG(IS_STARBOARD)
    // ShellMainDelegate::RunProcess leaks BrowserMainRunner on these platforms,
    // leaving background threads running after ContentMain returns with active
    // references to the clients and MemorySystem owned by mock_delegate_.
    std::ignore = mock_delegate_.release();
#endif
    Super::TearDown();
  }

  ContentMainDelegate* GetOptionalContentMainDelegateOverride() override {
    return mock_delegate_.get();
  }

  void TestBasicStartupComplete() {
    // The PostEarlyInitialization test checks that ContentMainRunnerImpl set up
    // the FeatureList. This test is invalid if it already exists
    // before starting.
    EXPECT_FALSE(base::FeatureList::GetInstance());
  }

  void TestPostEarlyInitialization() {
    // ContentMainRunnerImpl should have set up the ThreadPoolInstance and
    // FeatureList by this point.
    EXPECT_TRUE(base::ThreadPoolInstance::Get());
    EXPECT_TRUE(base::FeatureList::GetInstance());
  }

  std::unique_ptr<::testing::StrictMock<MockContentMainDelegate>>
      mock_delegate_ =
          std::make_unique<::testing::StrictMock<MockContentMainDelegate>>();
};

IN_PROC_BROWSER_TEST_F(ContentMainRunnerImplBrowserTest, StartupSequence) {
  // All of the work is done in SetUp().
  EXPECT_TRUE(base::FeatureList::GetInstance());
  EXPECT_TRUE(base::ThreadPoolInstance::Get());
  EXPECT_TRUE(GetContentClientForTesting());
}

}  // namespace

}  // namespace content
