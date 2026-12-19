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

#include "cobalt/browser/cobalt_browser_main_parts.h"

#include "base/memory/raw_ptr.h"
#include "base/test/bind.h"
#include "build/build_config.h"
#include "cobalt/shell/browser/shell.h"
#include "cobalt/shell/browser/shell_test_support.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace {

class TestCobaltBrowserMainParts : public CobaltBrowserMainParts {
 public:
  explicit TestCobaltBrowserMainParts(int* external_window_count = nullptr)
      : CobaltBrowserMainParts(/*deep_link=*/"", /*is_visible=*/true),
        external_window_count_(external_window_count) {}

  void RunInitializeMessageLoopContext() { InitializeMessageLoopContext(); }
  void FinishStorageMigration() { MarkStorageMigrationFinishedForTesting(); }
  int window_created_count() const { return window_created_count_; }

 protected:
  void CreateInitialWindow() override {
    ++window_created_count_;
    if (external_window_count_) {
      ++(*external_window_count_);
    }
  }

 private:
  int window_created_count_ = 0;
  raw_ptr<int> external_window_count_ = nullptr;
};

#if BUILDFLAG(IS_STARBOARD)
using CobaltBrowserMainPartsTest = content::ShellTestBase;

// On Starboard, InitializeMessageLoopContext() must defer initial window /
// LoadURL creation behind PostOrRunIfStorageMigrationFinished() so the web app
// cannot race startup migration or reconcile and cache stale localStorage
// credentials.
TEST_F(CobaltBrowserMainPartsTest,
       DefersInitialWindowCreationUntilStorageMigrationFinishes) {
  InitializeShell(/*is_visible=*/true);
  TestCobaltBrowserMainParts main_parts;

  main_parts.RunInitializeMessageLoopContext();
  EXPECT_TRUE(main_parts.has_pending_initial_window());
  EXPECT_EQ(0, main_parts.window_created_count())
      << "Initial window / LoadURL must wait until storage migration finishes.";

  bool callback_ran = false;
  int window_count_at_callback = -1;
  bool pending_at_callback = true;
  main_parts.SetInitialWindowCreatedCallback(base::BindLambdaForTesting([&]() {
    callback_ran = true;
    window_count_at_callback = main_parts.window_created_count();
    pending_at_callback = main_parts.has_pending_initial_window();
  }));
  EXPECT_FALSE(callback_ran);

  main_parts.FinishStorageMigration();
  EXPECT_FALSE(main_parts.has_pending_initial_window());
  EXPECT_EQ(1, main_parts.window_created_count())
      << "Deferred initial window creation must run once migration finishes.";
  EXPECT_TRUE(callback_ran);
  EXPECT_EQ(1, window_count_at_callback);
  EXPECT_FALSE(pending_at_callback);

  bool immediate_callback_ran = false;
  main_parts.SetInitialWindowCreatedCallback(
      base::BindLambdaForTesting([&]() { immediate_callback_ran = true; }));
  EXPECT_TRUE(immediate_callback_ran);
}

TEST_F(CobaltBrowserMainPartsTest,
       DestroyingWithPendingInitialWindowNotifiesWaiter) {
  bool callback_ran = false;
  {
    TestCobaltBrowserMainParts main_parts;
    main_parts.RunInitializeMessageLoopContext();
    ASSERT_TRUE(main_parts.has_pending_initial_window());
    main_parts.SetInitialWindowCreatedCallback(
        base::BindLambdaForTesting([&]() { callback_ran = true; }));
    EXPECT_FALSE(callback_ran);
  }
  EXPECT_TRUE(callback_ran);
}

// If the platform freezes a preloaded app before storage migration finishes,
// initial window creation must wait until OnUnfreeze() so no renderer or
// navigation starts while frozen.
TEST_F(CobaltBrowserMainPartsTest,
       DefersInitialWindowCreationWhileFrozenUntilUnfreeze) {
  InitializeShell(/*is_visible=*/false);
  TestCobaltBrowserMainParts main_parts;
  main_parts.RunInitializeMessageLoopContext();

  content::Shell::OnFreeze();
  ASSERT_TRUE(platform_->IsFrozen());

  bool callback_ran = false;
  main_parts.SetInitialWindowCreatedCallback(
      base::BindLambdaForTesting([&]() { callback_ran = true; }));

  main_parts.FinishStorageMigration();
  EXPECT_TRUE(main_parts.has_pending_initial_window());
  EXPECT_EQ(0, main_parts.window_created_count());
  EXPECT_FALSE(callback_ran);

  content::Shell::OnUnfreeze();
  EXPECT_FALSE(platform_->IsFrozen());
  EXPECT_FALSE(main_parts.has_pending_initial_window());
  EXPECT_EQ(1, main_parts.window_created_count());
  EXPECT_TRUE(callback_ran);
}

// If a preloaded app freezes and unfreezes before storage migration finishes,
// initial window creation runs as soon as migration completes.
TEST_F(CobaltBrowserMainPartsTest,
       UnfreezeBeforeMigrationCreatesInitialWindowWhenMigrationFinishes) {
  InitializeShell(/*is_visible=*/false);
  TestCobaltBrowserMainParts main_parts;
  main_parts.RunInitializeMessageLoopContext();

  content::Shell::OnFreeze();
  content::Shell::OnUnfreeze();
  EXPECT_FALSE(platform_->IsFrozen());
  EXPECT_EQ(0, main_parts.window_created_count());

  main_parts.FinishStorageMigration();
  EXPECT_FALSE(main_parts.has_pending_initial_window());
  EXPECT_EQ(1, main_parts.window_created_count());
}

// If a preloaded app stops while frozen after migration finishes, teardown
// notifies pending waiters and a subsequent OnUnfreeze() does not create a
// window.
TEST_F(CobaltBrowserMainPartsTest,
       DestroyingWhileFrozenBeforeUnfreezeCancelsDeferredWindow) {
  InitializeShell(/*is_visible=*/false);
  int window_created_count = 0;
  bool callback_ran = false;
  {
    TestCobaltBrowserMainParts main_parts(&window_created_count);
    main_parts.RunInitializeMessageLoopContext();
    content::Shell::OnFreeze();
    main_parts.FinishStorageMigration();
    ASSERT_TRUE(main_parts.has_pending_initial_window());
    ASSERT_EQ(0, window_created_count);
    main_parts.SetInitialWindowCreatedCallback(
        base::BindLambdaForTesting([&]() { callback_ran = true; }));
    EXPECT_FALSE(callback_ran);
  }
  EXPECT_TRUE(callback_ran);

  content::Shell::OnUnfreeze();
  EXPECT_EQ(0, window_created_count);
}

// If the app stops during preload and storage migration finishes after
// Shell::Shutdown() clears the platform delegate, teardown skips creating a new
// window and still unblocks any waiter.
TEST_F(CobaltBrowserMainPartsTest,
       SkipsInitialWindowCreationAfterShellShutdown) {
  InitializeShell(/*is_visible=*/false);
  TestCobaltBrowserMainParts main_parts;
  main_parts.RunInitializeMessageLoopContext();
  bool callback_ran = false;
  main_parts.SetInitialWindowCreatedCallback(
      base::BindLambdaForTesting([&]() { callback_ran = true; }));

  ClearPlatform();
  content::Shell::Shutdown();
  main_parts.FinishStorageMigration();

  EXPECT_FALSE(main_parts.has_pending_initial_window());
  EXPECT_EQ(0, main_parts.window_created_count());
  EXPECT_TRUE(callback_ran);
}
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace
}  // namespace cobalt
