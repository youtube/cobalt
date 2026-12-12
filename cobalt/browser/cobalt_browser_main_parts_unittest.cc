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

#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace {

class TestCobaltBrowserMainParts : public CobaltBrowserMainParts {
 public:
  TestCobaltBrowserMainParts()
      : CobaltBrowserMainParts(/*deep_link=*/"", /*is_visible=*/true) {}

  void RunInitializeMessageLoopContext() { InitializeMessageLoopContext(); }
  void FinishStorageMigration() { MarkStorageMigrationFinishedForTesting(); }
  int window_created_count() const { return window_created_count_; }

 protected:
  void CreateInitialWindow() override { ++window_created_count_; }

 private:
  int window_created_count_ = 0;
};

#if BUILDFLAG(IS_STARBOARD)
// PR #13962 / F-01 (High): On Starboard, InitializeMessageLoopContext() must
// defer initial window / LoadURL creation behind
// PostOrRunIfStorageMigrationFinished() so the web app cannot race startup
// migration or reconcile and cache stale localStorage credentials.
TEST(CobaltBrowserMainPartsTest,
     PR13962_DefersInitialWindowCreationUntilStorageMigrationFinishes) {
  base::test::TaskEnvironment task_environment;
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

TEST(CobaltBrowserMainPartsTest,
     DestroyingWithPendingInitialWindowNotifiesWaiter) {
  base::test::TaskEnvironment task_environment;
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
#endif  // BUILDFLAG(IS_STARBOARD)

}  // namespace
}  // namespace cobalt
