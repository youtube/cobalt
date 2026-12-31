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

#include "starboard/shared/starboard/application.h"

#include <signal.h>

#include <array>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <tuple>
#include <vector>

#include "starboard/common/check_op.h"
#include "starboard/common/command_line.h"
#include "starboard/event.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {

// Provides human-readable state names in GoogleTest failure diffs via ADL.
void PrintTo(Application::State state, std::ostream* os) {
  switch (state) {
    case Application::kStateUnstarted:
      *os << "kStateUnstarted";
      return;
    case Application::kStateStarted:
      *os << "kStateStarted";
      return;
    case Application::kStateBlurred:
      *os << "kStateBlurred";
      return;
    case Application::kStateConcealed:
      *os << "kStateConcealed";
      return;
    case Application::kStateFrozen:
      *os << "kStateFrozen";
      return;
    case Application::kStateStopped:
      *os << "kStateStopped";
      return;
  }
  *os << "State(" << static_cast<int>(state) << ")";
}

namespace {

using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr int kSuspendSignals[] = {SIGUSR1, SIGUSR2, SIGCONT,
                                   SIGTSTP, SIGPWR,  SIGWINCH};

// Records events delivered to the app's SbEventHandle callback.
struct DeliveredEvents {
  std::vector<SbEventType> types;
  std::string last_start_link;
};

DeliveredEvents* g_delivered_events = nullptr;

void RecordDeliveredEvent(const SbEvent* event) {
  if (!g_delivered_events || !event) {
    return;
  }
  g_delivered_events->types.push_back(event->type);
  if (event->type == kSbEventTypeStart && event->data != nullptr) {
    const auto* start_data = static_cast<const SbEventStartData*>(event->data);
    g_delivered_events->last_start_link =
        start_data->link ? start_data->link : "";
  }
}

const char* LifecycleModeName(bool use_verified_lifecycle) {
  return use_verified_lifecycle ? "Verified" : "Legacy";
}

class TestApplication : public Application {
 public:
  explicit TestApplication(bool use_verified_lifecycle = false)
      : Application(&RecordDeliveredEvent) {
    if (use_verified_lifecycle) {
      const char* argv[] = {"application_test", "--use_verified_app_lifecycle"};
      SetCommandLine(2, argv);
    } else {
      const char* argv[] = {"application_test"};
      SetCommandLine(1, argv);
    }
  }

  State CurrentState() const { return state(); }
  int CurrentErrorLevel() const { return error_level(); }
  int suspend_calls() const { return suspend_calls_; }
  int resume_calls() const { return resume_calls_; }

  // Dispatches a single Event via Application::DispatchAndDelete().
  bool Dispatch(SbEventType type,
                void* data = nullptr,
                EventHandledCallback callback = nullptr,
                int error_level = 0) {
    auto* event = new Event(type, data, callback);
    event->error_level = error_level;
    return DispatchAndDelete(event);
  }

  void TriggerDispatchStart(int64_t timestamp) { DispatchStart(timestamp); }

  void ClearRecordedObservations() {
    g_delivered_events->types.clear();
    suspend_calls_ = 0;
    resume_calls_ = 0;
  }

  // Advances a newly constructed TestApplication from kStateUnstarted to
  // |target| and resets recorded observations so parameterized tests observe
  // only the transition under test.
  void DriveToStateForSetup(State target) {
    SB_CHECK_EQ(CurrentState(), kStateUnstarted);
    switch (target) {
      case kStateUnstarted:
        break;
      case kStateStarted:
        SB_CHECK(Dispatch(kSbEventTypeStart));
        break;
      case kStateBlurred:
        SB_CHECK(Dispatch(kSbEventTypeStart));
        SB_CHECK(Dispatch(kSbEventTypeBlur));
        break;
      case kStateConcealed:
        SB_CHECK(Dispatch(kSbEventTypePreload));
        break;
      case kStateFrozen:
        SB_CHECK(Dispatch(kSbEventTypePreload));
        SB_CHECK(Dispatch(kSbEventTypeFreeze));
        break;
      case kStateStopped:
        SB_CHECK(!Dispatch(kSbEventTypeStop));
        break;
    }
    SB_CHECK_EQ(CurrentState(), target);
    ClearRecordedObservations();
  }

 protected:
  void OnSuspend() override { ++suspend_calls_; }
  void OnResume() override { ++resume_calls_; }

  Event* GetNextEvent() override { return nullptr; }
  void Inject(Event* event) override { delete event; }
  void InjectTimedEvent(TimedEvent* timed_event) override {
    delete timed_event;
  }
  void CancelTimedEvent(SbEventId /*event_id*/) override {}
  TimedEvent* GetNextDueTimedEvent() override { return nullptr; }
  int64_t GetNextTimedEventTargetTime() override {
    return std::numeric_limits<int64_t>::max();
  }

 private:
  int suspend_calls_ = 0;
  int resume_calls_ = 0;
};

// Isolates each test's Application singleton and masks suspend signals while
// the test harness's Application instance is swapped out.
class ApplicationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    delivered_events_ = std::make_unique<DeliveredEvents>();
    g_delivered_events = delivered_events_.get();
    struct sigaction ignore_action = {};
    ignore_action.sa_handler = SIG_IGN;
    ::sigemptyset(&ignore_action.sa_mask);
    for (size_t i = 0; i < saved_suspend_actions_.size(); ++i) {
      ASSERT_EQ(::sigaction(kSuspendSignals[i], &ignore_action,
                            &saved_suspend_actions_[i]),
                0);
      saved_suspend_action_count_ = i + 1;
    }
    scoped_instance_reset_ =
        std::make_unique<Application::ScopedInstanceResetForTesting>();
  }

  void TearDown() override {
    scoped_instance_reset_.reset();
    for (size_t i = 0; i < saved_suspend_action_count_; ++i) {
      ::sigaction(kSuspendSignals[i], &saved_suspend_actions_[i], nullptr);
    }
    saved_suspend_action_count_ = 0;
    g_delivered_events = nullptr;
    delivered_events_.reset();
  }

  std::unique_ptr<DeliveredEvents> delivered_events_;
  std::unique_ptr<Application::ScopedInstanceResetForTesting>
      scoped_instance_reset_;
  std::array<struct sigaction, std::size(kSuspendSignals)>
      saved_suspend_actions_ = {};
  size_t saved_suspend_action_count_ = 0;
};

struct TransitionCase {
  const char* name;
  Application::State initial_state;
  SbEventType incoming_event;
  Application::State expected_state;
  std::vector<SbEventType> expected_delivered_events = {};
  bool expected_keep_running = true;
  int expected_suspend_calls = 0;
  int expected_resume_calls = 0;

  TransitionCase WithStopLoop() {
    expected_keep_running = false;
    return *this;
  }
  TransitionCase WithSuspend() {
    expected_suspend_calls = 1;
    return *this;
  }
  TransitionCase WithResume() {
    expected_resume_calls = 1;
    return *this;
  }
};

TransitionCase NoOp(const char* name,
                    Application::State state,
                    SbEventType event) {
  return {name, state, event, state};
}

TransitionCase Transitions(
    const char* name,
    Application::State initial_state,
    SbEventType event,
    Application::State expected_state,
    std::initializer_list<SbEventType> expected_delivered_events) {
  return {name, initial_state, event, expected_state,
          expected_delivered_events};
}

class ApplicationTransitionTest
    : public ApplicationTest,
      public ::testing::WithParamInterface<std::tuple<bool, TransitionCase>> {};

TEST_P(ApplicationTransitionTest, DeliversExpectedLifecycleSequence) {
  const bool use_verified = std::get<0>(GetParam());
  const TransitionCase& tc = std::get<1>(GetParam());
  TestApplication app(use_verified);
  app.DriveToStateForSetup(tc.initial_state);

  const bool keep_running = app.Dispatch(tc.incoming_event);

  EXPECT_EQ(keep_running, tc.expected_keep_running);
  EXPECT_EQ(app.CurrentState(), tc.expected_state);
  EXPECT_THAT(delivered_events_->types,
              ContainerEq(tc.expected_delivered_events));
  EXPECT_EQ(app.suspend_calls(), tc.expected_suspend_calls);
  EXPECT_EQ(app.resume_calls(), tc.expected_resume_calls);
}

INSTANTIATE_TEST_SUITE_P(
    AllStateEventPairs,
    ApplicationTransitionTest,
    ::testing::Combine(
        ::testing::Bool(),
        ::testing::Values(
            // From kStateUnstarted
            Transitions("UnstartedPreload",
                        Application::kStateUnstarted,
                        kSbEventTypePreload,
                        Application::kStateConcealed,
                        {kSbEventTypePreload}),
            Transitions("UnstartedStart",
                        Application::kStateUnstarted,
                        kSbEventTypeStart,
                        Application::kStateStarted,
                        {kSbEventTypeStart}),
            NoOp("UnstartedBlur",
                 Application::kStateUnstarted,
                 kSbEventTypeBlur),
            NoOp("UnstartedFocus",
                 Application::kStateUnstarted,
                 kSbEventTypeFocus),
            NoOp("UnstartedConceal",
                 Application::kStateUnstarted,
                 kSbEventTypeConceal),
            NoOp("UnstartedReveal",
                 Application::kStateUnstarted,
                 kSbEventTypeReveal),
            NoOp("UnstartedFreeze",
                 Application::kStateUnstarted,
                 kSbEventTypeFreeze),
            NoOp("UnstartedUnfreeze",
                 Application::kStateUnstarted,
                 kSbEventTypeUnfreeze),
            Transitions("UnstartedStop",
                        Application::kStateUnstarted,
                        kSbEventTypeStop,
                        Application::kStateStopped,
                        {})
                .WithStopLoop(),

            // From kStateStarted
            NoOp("StartedPreload",
                 Application::kStateStarted,
                 kSbEventTypePreload),
            NoOp("StartedStart", Application::kStateStarted, kSbEventTypeStart),
            Transitions("StartedBlur",
                        Application::kStateStarted,
                        kSbEventTypeBlur,
                        Application::kStateBlurred,
                        {kSbEventTypeBlur}),
            NoOp("StartedFocus", Application::kStateStarted, kSbEventTypeFocus),
            Transitions("StartedConceal",
                        Application::kStateStarted,
                        kSbEventTypeConceal,
                        Application::kStateConcealed,
                        {kSbEventTypeBlur, kSbEventTypeConceal}),
            NoOp("StartedReveal",
                 Application::kStateStarted,
                 kSbEventTypeReveal),
            Transitions("StartedFreeze",
                        Application::kStateStarted,
                        kSbEventTypeFreeze,
                        Application::kStateFrozen,
                        {kSbEventTypeBlur, kSbEventTypeConceal,
                         kSbEventTypeFreeze})
                .WithSuspend(),
            NoOp("StartedUnfreeze",
                 Application::kStateStarted,
                 kSbEventTypeUnfreeze),
            Transitions("StartedStop",
                        Application::kStateStarted,
                        kSbEventTypeStop,
                        Application::kStateStopped,
                        {kSbEventTypeBlur, kSbEventTypeConceal,
                         kSbEventTypeFreeze, kSbEventTypeStop})
                .WithStopLoop()
                .WithSuspend(),

            // From kStateBlurred
            NoOp("BlurredPreload",
                 Application::kStateBlurred,
                 kSbEventTypePreload),
            Transitions("BlurredStart",
                        Application::kStateBlurred,
                        kSbEventTypeStart,
                        Application::kStateStarted,
                        {kSbEventTypeFocus}),
            NoOp("BlurredBlur", Application::kStateBlurred, kSbEventTypeBlur),
            Transitions("BlurredFocus",
                        Application::kStateBlurred,
                        kSbEventTypeFocus,
                        Application::kStateStarted,
                        {kSbEventTypeFocus}),
            Transitions("BlurredConceal",
                        Application::kStateBlurred,
                        kSbEventTypeConceal,
                        Application::kStateConcealed,
                        {kSbEventTypeConceal}),
            NoOp("BlurredReveal",
                 Application::kStateBlurred,
                 kSbEventTypeReveal),
            Transitions("BlurredFreeze",
                        Application::kStateBlurred,
                        kSbEventTypeFreeze,
                        Application::kStateFrozen,
                        {kSbEventTypeConceal, kSbEventTypeFreeze})
                .WithSuspend(),
            NoOp("BlurredUnfreeze",
                 Application::kStateBlurred,
                 kSbEventTypeUnfreeze),
            Transitions("BlurredStop",
                        Application::kStateBlurred,
                        kSbEventTypeStop,
                        Application::kStateStopped,
                        {kSbEventTypeConceal, kSbEventTypeFreeze,
                         kSbEventTypeStop})
                .WithStopLoop()
                .WithSuspend(),

            // From kStateConcealed
            NoOp("ConcealedPreload",
                 Application::kStateConcealed,
                 kSbEventTypePreload),
            Transitions("ConcealedStart",
                        Application::kStateConcealed,
                        kSbEventTypeStart,
                        Application::kStateStarted,
                        {kSbEventTypeReveal, kSbEventTypeFocus}),
            NoOp("ConcealedBlur",
                 Application::kStateConcealed,
                 kSbEventTypeBlur),
            Transitions("ConcealedFocus",
                        Application::kStateConcealed,
                        kSbEventTypeFocus,
                        Application::kStateStarted,
                        {kSbEventTypeReveal, kSbEventTypeFocus}),
            NoOp("ConcealedConceal",
                 Application::kStateConcealed,
                 kSbEventTypeConceal),
            Transitions("ConcealedReveal",
                        Application::kStateConcealed,
                        kSbEventTypeReveal,
                        Application::kStateBlurred,
                        {kSbEventTypeReveal}),
            Transitions("ConcealedFreeze",
                        Application::kStateConcealed,
                        kSbEventTypeFreeze,
                        Application::kStateFrozen,
                        {kSbEventTypeFreeze})
                .WithSuspend(),
            NoOp("ConcealedUnfreeze",
                 Application::kStateConcealed,
                 kSbEventTypeUnfreeze),
            Transitions("ConcealedStop",
                        Application::kStateConcealed,
                        kSbEventTypeStop,
                        Application::kStateStopped,
                        {kSbEventTypeFreeze, kSbEventTypeStop})
                .WithStopLoop()
                .WithSuspend(),

            // From kStateFrozen
            NoOp("FrozenPreload",
                 Application::kStateFrozen,
                 kSbEventTypePreload),
            Transitions("FrozenStart",
                        Application::kStateFrozen,
                        kSbEventTypeStart,
                        Application::kStateStarted,
                        {kSbEventTypeUnfreeze, kSbEventTypeReveal,
                         kSbEventTypeFocus})
                .WithResume(),
            NoOp("FrozenBlur", Application::kStateFrozen, kSbEventTypeBlur),
            Transitions("FrozenFocus",
                        Application::kStateFrozen,
                        kSbEventTypeFocus,
                        Application::kStateStarted,
                        {kSbEventTypeUnfreeze, kSbEventTypeReveal,
                         kSbEventTypeFocus})
                .WithResume(),
            NoOp("FrozenConceal",
                 Application::kStateFrozen,
                 kSbEventTypeConceal),
            Transitions("FrozenReveal",
                        Application::kStateFrozen,
                        kSbEventTypeReveal,
                        Application::kStateBlurred,
                        {kSbEventTypeUnfreeze, kSbEventTypeReveal})
                .WithResume(),
            NoOp("FrozenFreeze", Application::kStateFrozen, kSbEventTypeFreeze),
            Transitions("FrozenUnfreeze",
                        Application::kStateFrozen,
                        kSbEventTypeUnfreeze,
                        Application::kStateConcealed,
                        {kSbEventTypeUnfreeze})
                .WithResume(),
            Transitions("FrozenStop",
                        Application::kStateFrozen,
                        kSbEventTypeStop,
                        Application::kStateStopped,
                        {kSbEventTypeStop})
                .WithStopLoop(),

            // From kStateStopped
            NoOp("StoppedPreload",
                 Application::kStateStopped,
                 kSbEventTypePreload),
            NoOp("StoppedStart", Application::kStateStopped, kSbEventTypeStart),
            NoOp("StoppedBlur", Application::kStateStopped, kSbEventTypeBlur),
            NoOp("StoppedFocus", Application::kStateStopped, kSbEventTypeFocus),
            NoOp("StoppedConceal",
                 Application::kStateStopped,
                 kSbEventTypeConceal),
            NoOp("StoppedReveal",
                 Application::kStateStopped,
                 kSbEventTypeReveal),
            NoOp("StoppedFreeze",
                 Application::kStateStopped,
                 kSbEventTypeFreeze),
            NoOp("StoppedUnfreeze",
                 Application::kStateStopped,
                 kSbEventTypeUnfreeze),
            NoOp("StoppedStop", Application::kStateStopped, kSbEventTypeStop))),
    [](const ::testing::TestParamInfo<std::tuple<bool, TransitionCase>>& info) {
      return std::string(LifecycleModeName(std::get<0>(info.param))) + "_" +
             std::get<1>(info.param).name;
    });

struct FreezeCallbackCase {
  const char* name;
  Application::State initial_state;
  bool expected_should_suspend;
};

class ApplicationFreezeCallbackTest
    : public ApplicationTest,
      public ::testing::WithParamInterface<
          std::tuple<bool, FreezeCallbackCase>> {};

TEST_P(ApplicationFreezeCallbackTest,
       ReportsShouldSuspendOnlyOnRealTransition) {
  const bool use_verified = std::get<0>(GetParam());
  const FreezeCallbackCase& tc = std::get<1>(GetParam());
  TestApplication app(use_verified);
  app.DriveToStateForSetup(tc.initial_state);
  struct FreezeProbe {
    TestApplication* app = nullptr;
    int callback_calls = 0;
    bool saw_should_suspend = false;
  } probe{&app};
  auto on_freeze_done = [](void* raw) {
    auto* p = static_cast<FreezeProbe*>(raw);
    ++p->callback_calls;
    p->saw_should_suspend = p->app->ShouldSuspendAfterFreeze();
  };

  const bool keep_running =
      app.Dispatch(kSbEventTypeFreeze, &probe, on_freeze_done);

  EXPECT_TRUE(keep_running);
  EXPECT_EQ(probe.callback_calls, 1);
  EXPECT_EQ(probe.saw_should_suspend, tc.expected_should_suspend);
  EXPECT_FALSE(app.ShouldSuspendAfterFreeze());
}

INSTANTIATE_TEST_SUITE_P(
    AllInitialStates,
    ApplicationFreezeCallbackTest,
    ::testing::Combine(
        ::testing::Bool(),
        ::testing::Values(
            FreezeCallbackCase{"FromUnstarted", Application::kStateUnstarted,
                               false},
            FreezeCallbackCase{"FromStarted", Application::kStateStarted, true},
            FreezeCallbackCase{"FromBlurred", Application::kStateBlurred, true},
            FreezeCallbackCase{"FromConcealed", Application::kStateConcealed,
                               true},
            FreezeCallbackCase{"FromFrozen", Application::kStateFrozen, false},
            FreezeCallbackCase{"FromStopped", Application::kStateStopped,
                               false})),
    [](const ::testing::TestParamInfo<std::tuple<bool, FreezeCallbackCase>>&
           info) {
      return std::string(LifecycleModeName(std::get<0>(info.param))) + "_" +
             std::get<1>(info.param).name;
    });

class ApplicationBehaviorTest : public ApplicationTest,
                                public ::testing::WithParamInterface<bool> {};

TEST_P(ApplicationBehaviorTest,
       StopFromUnstartedRecordsErrorLevelWithoutDeliveringEvents) {
  constexpr int kNonZeroExitCode = 42;
  TestApplication app(GetParam());

  const bool keep_running =
      app.Dispatch(kSbEventTypeStop, nullptr, nullptr, kNonZeroExitCode);

  EXPECT_FALSE(keep_running);
  EXPECT_EQ(app.CurrentState(), Application::kStateStopped);
  EXPECT_EQ(app.CurrentErrorLevel(), kNonZeroExitCode);
  EXPECT_THAT(delivered_events_->types, IsEmpty());
}

TEST_P(ApplicationBehaviorTest, StopFromStartedRecordsErrorLevel) {
  constexpr int kNonZeroExitCode = 7;
  TestApplication app(GetParam());
  app.Dispatch(kSbEventTypeStart);

  const bool keep_running =
      app.Dispatch(kSbEventTypeStop, nullptr, nullptr, kNonZeroExitCode);

  EXPECT_FALSE(keep_running);
  EXPECT_EQ(app.CurrentState(), Application::kStateStopped);
  EXPECT_EQ(app.CurrentErrorLevel(), kNonZeroExitCode);
}

TEST_P(ApplicationBehaviorTest,
       RedundantStopWhileStoppedPreservesOriginalErrorLevel) {
  constexpr int kInitialExitCode = 7;
  constexpr int kRedundantExitCode = 99;
  TestApplication app(GetParam());
  app.Dispatch(kSbEventTypeStart);
  app.Dispatch(kSbEventTypeStop, nullptr, nullptr, kInitialExitCode);

  const bool keep_running =
      app.Dispatch(kSbEventTypeStop, nullptr, nullptr, kRedundantExitCode);

  EXPECT_TRUE(keep_running);
  EXPECT_EQ(app.CurrentErrorLevel(), kInitialExitCode);
}

TEST_P(ApplicationBehaviorTest, LinkWhileUnstartedIsDeferredUntilStart) {
  constexpr int64_t kArbitraryTimestamp = 12345;
  char deep_link[] = "https://www.youtube.com/tv?v=test";
  TestApplication app(GetParam());

  app.Dispatch(kSbEventTypeLink, deep_link);
  app.TriggerDispatchStart(kArbitraryTimestamp);

  EXPECT_THAT(delivered_events_->types, ElementsAre(kSbEventTypeStart));
  EXPECT_EQ(delivered_events_->last_start_link,
            "https://www.youtube.com/tv?v=test");
  EXPECT_EQ(app.CurrentState(), Application::kStateStarted);
}

TEST_P(ApplicationBehaviorTest,
       NonLinkNonLifecycleEventWhileUnstartedIsDropped) {
  TestApplication app(GetParam());

  const bool keep_running = app.Dispatch(kSbEventTypeLowMemory);

  EXPECT_TRUE(keep_running);
  EXPECT_THAT(delivered_events_->types, IsEmpty());
  EXPECT_EQ(app.CurrentState(), Application::kStateUnstarted);
}

TEST_P(ApplicationBehaviorTest, NonLifecycleEventWhileStartedPassesThrough) {
  TestApplication app(GetParam());
  app.Dispatch(kSbEventTypeStart);
  app.ClearRecordedObservations();

  const bool keep_running = app.Dispatch(kSbEventTypeLowMemory);

  EXPECT_TRUE(keep_running);
  EXPECT_THAT(delivered_events_->types, ElementsAre(kSbEventTypeLowMemory));
  EXPECT_EQ(app.CurrentState(), Application::kStateStarted);
}

TEST_P(ApplicationBehaviorTest,
       ScheduledEventRunsCallbackWithoutCallingEventHandler) {
  TestApplication app(GetParam());
  app.Dispatch(kSbEventTypeStart);
  app.ClearRecordedObservations();
  int callback_calls = 0;
  auto* timed_event = new Application::TimedEvent(
      /*eid=*/1, [](void* ctx) { ++(*static_cast<int*>(ctx)); },
      &callback_calls, /*delay=*/0);

  const bool keep_running =
      app.Dispatch(kSbEventTypeScheduled, timed_event,
                   &Application::DeleteDestructor<Application::TimedEvent>);

  EXPECT_TRUE(keep_running);
  EXPECT_EQ(callback_calls, 1);
  EXPECT_THAT(delivered_events_->types, IsEmpty());
  EXPECT_EQ(app.CurrentState(), Application::kStateStarted);
}

INSTANTIATE_TEST_SUITE_P(LegacyAndVerified,
                         ApplicationBehaviorTest,
                         ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) {
                           return LifecycleModeName(info.param);
                         });

}  // namespace
}  // namespace starboard
