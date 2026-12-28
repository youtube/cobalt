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

#include "cobalt/wasm/host/system/page_visibility_watch.h"

#include <cstdint>
#include <memory>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "cobalt/wasm/gen/host/system_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt::wasm {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// An instance with no engine and no memory.
class FakeWasmEnv : public WasmEnv {
 public:
  FakeWasmEnv() : WasmEnv(base::SingleThreadTaskRunner::GetCurrentDefault()) {}

 private:
  GuestMemory GetGuestMemory() override { return {}; }
};

class PageVisibilityWatchTest : public ::testing::Test {
 protected:
  uint32_t Watch() {
    return cobalt_system_watch_page_visibility(
        env_->GetWeakPtr(),
        base::BindRepeating(&PageVisibilityWatchTest::OnCall,
                            base::Unretained(this)));
  }

  void Unwatch(uint32_t watch) {
    cobalt_system_unwatch_page_visibility(env_->GetWeakPtr(), watch);
  }

  void OnCall(bool visible) {
    calls_.push_back(visible);
    if (on_call_) {
      on_call_.Run();
    }
  }

  void RunTasks() { task_environment_.RunUntilIdle(); }

  base::test::SingleThreadTaskEnvironment task_environment_;
  std::unique_ptr<FakeWasmEnv> env_ = std::make_unique<FakeWasmEnv>();
  // The values that the guest got.
  std::vector<bool> calls_;
  // What the guest does in the callback.
  base::RepeatingClosure on_call_;
};

TEST_F(PageVisibilityWatchTest, TellsTheGuestOfEachChange) {
  Watch();
  RunTasks();
  EXPECT_THAT(calls_, IsEmpty());

  env_->SetPageVisible(false);
  // The guest may be running, in a nested loop.
  EXPECT_THAT(calls_, IsEmpty());
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));

  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false, true));
}

TEST_F(PageVisibilityWatchTest, NeverTellsTheSameTwiceInARow) {
  Watch();
  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, IsEmpty());
  env_->SetPageVisible(false);
  env_->SetPageVisible(false);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));
}

// A frozen thread runs the tasks later. The video surface may be another one by
// then, so the guest has to hear that the page was hidden.
TEST_F(PageVisibilityWatchTest, TellsOfChangesThatAreOver) {
  Watch();
  env_->SetPageVisible(false);
  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false, true));
}

TEST_F(PageVisibilityWatchTest, TellsANewWatchThatThePageIsHidden) {
  env_->SetPageVisible(false);
  Watch();
  // The guest can't be called inside the import.
  EXPECT_THAT(calls_, IsEmpty());
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));

  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false, true));
}

TEST_F(PageVisibilityWatchTest, TellsNothingAfterTheWatchEnded) {
  const uint32_t watch = Watch();
  // The call is posted already.
  env_->SetPageVisible(false);
  Unwatch(watch);
  Unwatch(watch);
  Unwatch(Watch());
  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, IsEmpty());
}

TEST_F(PageVisibilityWatchTest, GuestCanEndTheWatchInTheCallback) {
  const uint32_t watch = Watch();
  on_call_ = base::BindLambdaForTesting([&] { Unwatch(watch); });
  env_->SetPageVisible(false);
  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));
}

TEST_F(PageVisibilityWatchTest, TellsEachWatch) {
  Watch();
  Watch();
  env_->SetPageVisible(false);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false, false));
}

TEST_F(PageVisibilityWatchTest, TellsNothingAfterAFault) {
  Watch();
  Watch();
  // The first of the two calls faults, so there is no second one.
  on_call_ = base::BindLambdaForTesting([&] { env_->Fault(); });
  env_->SetPageVisible(false);
  RunTasks();
  env_->SetPageVisible(true);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));
}

// The worker can be terminated while it is frozen in a call of the guest.
TEST_F(PageVisibilityWatchTest, EnvCanBeDestroyedInTheCallback) {
  Watch();
  Watch();
  on_call_ = base::BindLambdaForTesting([&] { env_.reset(); });
  env_->SetPageVisible(false);
  RunTasks();
  EXPECT_THAT(calls_, ElementsAre(false));
}

}  // namespace
}  // namespace cobalt::wasm
