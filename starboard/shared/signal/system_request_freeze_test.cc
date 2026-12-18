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

#include "starboard/shared/signal/system_request_freeze.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "starboard/event.h"
#include "starboard/shared/starboard/application.h"
#include "starboard/shared/starboard/queue_application.h"
#include "starboard/system.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

extern char** environ;

namespace starboard {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;

constexpr auto kDefaultTimeout = std::chrono::milliseconds(3000);
constexpr int kSuspendSignals[] = {SIGUSR1, SIGUSR2, SIGCONT,
                                   SIGTSTP, SIGPWR,  SIGWINCH};

// -----------------------------------------------------------------------------
// Layer 1: Deterministic in-process unit tests for FreezeDone() + Application.
// -----------------------------------------------------------------------------

class TestQueueApplication : public QueueApplication {
 public:
  TestQueueApplication(SbEventHandleCallback callback, bool start_immediate)
      : QueueApplication(callback), start_immediate_(start_immediate) {}

  State CurrentState() const { return state(); }

 protected:
  bool IsStartImmediate() override { return start_immediate_; }

  bool MayHaveSystemEvents() override { return false; }

  Event* WaitForSystemEventWithTimeout(int64_t /*time*/) override {
    return nullptr;
  }

  void WakeSystemEventWait() override {}

 private:
  const bool start_immediate_;
};

struct InProcessHarnessState {
  std::mutex mu;
  std::condition_variable cv;

  TestQueueApplication* app = nullptr;
  Application::State last_state = Application::kStateUnstarted;
  bool app_ready = false;
  bool exited = false;
  bool destroying = false;
  int exit_code = -1;
  int active_external_calls = 0;

  std::optional<SbEventType> block_on_event;
  bool blocked = false;
  bool released = false;
  bool stop_on_freeze_callback = false;

  std::vector<SbEventType> dispatched_events;
  std::vector<Application::State> states_at_stop_call;
  int stop_calls = 0;
};

InProcessHarnessState* g_harness = nullptr;

void TestEventCallback(const SbEvent* event) {
  auto* state = g_harness;
  if (!state) {
    return;
  }

  bool should_block = false;
  bool should_request_stop = false;
  {
    std::lock_guard lock(state->mu);
    state->dispatched_events.push_back(event->type);
    if (event->type == kSbEventTypeFreeze && state->stop_on_freeze_callback) {
      should_request_stop = true;
      state->stop_on_freeze_callback = false;
    }
    if (state->block_on_event.has_value() &&
        *state->block_on_event == event->type) {
      should_block = true;
      state->blocked = true;
    }
  }
  state->cv.notify_all();

  if (should_request_stop) {
    Application::Get()->Stop(0);
  }

  if (should_block) {
    std::unique_lock lock(state->mu);
    state->cv.wait_for(lock, kDefaultTimeout, [&] { return state->released; });
  }
}

void RecordStopCall() {
  auto* state = g_harness;
  if (!state) {
    return;
  }
  std::lock_guard lock(state->mu);
  ++state->stop_calls;
  if (state->app) {
    state->states_at_stop_call.push_back(state->app->CurrentState());
  }
  state->cv.notify_all();
}

class SystemRequestFreezeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    harness_ = std::make_unique<InProcessHarnessState>();
    g_harness = harness_.get();
    prev_stop_handler_ = SetFreezeDoneStopHandlerForTesting(&RecordStopCall);
    // Ignore process-wide suspend signal dispositions while swapping g_instance
    // so incidental signals (e.g. SIGWINCH from a terminal resize) cannot reach
    // TestQueueApplication via the runner's live SignalHandlTh.
    // pthread_sigmask() only affects this thread (which already inherits these
    // signals blocked), and UninstallSuspendSignalHandlers() cannot be reversed
    // because SignalHandlerThread is a one-shot static thread. This still
    // assumes no suspend handler is mid-execution during SetUp().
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
    StopAndJoinIfRunning();
    scoped_instance_reset_.reset();
    for (size_t i = 0; i < saved_suspend_action_count_; ++i) {
      ::sigaction(kSuspendSignals[i], &saved_suspend_actions_[i], nullptr);
    }
    saved_suspend_action_count_ = 0;
    SetFreezeDoneStopHandlerForTesting(prev_stop_handler_);
    g_harness = nullptr;
    harness_.reset();
  }

  void StartApp(bool start_immediate = true) {
    worker_ = std::thread([this, start_immediate]() {
      int exit_code = -1;
      {
        TestQueueApplication app(&TestEventCallback, start_immediate);
        {
          std::lock_guard lock(harness_->mu);
          harness_->app = &app;
          harness_->app_ready = true;
        }
        harness_->cv.notify_all();

        char arg0[] = "system_request_freeze_test";
        char* argv[] = {arg0, nullptr};
        exit_code = app.Run(1, argv);

        // Wait for any in-flight external call (e.g. TearDown's Stop(0)) to
        // return before destroying TestQueueApplication, matching
        // SbRunStarboardMain joining SignalHandlTh before ~ApplicationX11().
        {
          std::unique_lock lock(harness_->mu);
          harness_->cv.wait(
              lock, [&] { return harness_->active_external_calls == 0; });
          harness_->destroying = true;
        }

        // Keep harness_->app valid while ~TestQueueApplication /
        // ~QueueApplication runs (e.g., ~EventQueue draining leftover events).
      }
      {
        std::lock_guard lock(harness_->mu);
        harness_->app = nullptr;
        harness_->exited = true;
        harness_->exit_code = exit_code;
      }
      harness_->cv.notify_all();
    });

    std::unique_lock lock(harness_->mu);
    ASSERT_TRUE(harness_->cv.wait_for(lock, kDefaultTimeout,
                                      [&] { return harness_->app_ready; }));
    if (start_immediate) {
      ASSERT_TRUE(harness_->cv.wait_for(lock, kDefaultTimeout, [&] {
        return std::find(harness_->dispatched_events.begin(),
                         harness_->dispatched_events.end(),
                         kSbEventTypeStart) !=
               harness_->dispatched_events.end();
      }));
    }
  }

  void ArmBlockOnEvent(SbEventType type) {
    std::lock_guard lock(harness_->mu);
    harness_->block_on_event = type;
    harness_->blocked = false;
    harness_->released = false;
  }

  bool WaitUntilBlocked() {
    std::unique_lock lock(harness_->mu);
    return harness_->cv.wait_for(lock, kDefaultTimeout,
                                 [&] { return harness_->blocked; });
  }

  void ReleaseBlock() {
    {
      std::lock_guard lock(harness_->mu);
      harness_->released = true;
      harness_->block_on_event.reset();
    }
    harness_->cv.notify_all();
  }

  // Enqueues a WindowSizeChanged event on the FIFO event queue and waits until
  // its destructor callback runs on the application thread. When this returns
  // true, every event queued prior to this call has finished DispatchAndDelete
  // and its ~Event() destructor (including FreezeDone).
  bool WaitUntilQueueDrained() {
    struct Barrier {
      std::mutex mu;
      std::condition_variable cv;
      bool done = false;
    };
    auto barrier = std::make_shared<Barrier>();
    auto* holder = new std::shared_ptr<Barrier>(barrier);
    Application::Get()->WindowSizeChanged(holder, [](void* raw) {
      auto* ptr = static_cast<std::shared_ptr<Barrier>*>(raw);
      if (auto* state = g_harness) {
        std::lock_guard lock(state->mu);
        if (state->app) {
          state->last_state = state->app->CurrentState();
        }
      }
      {
        std::lock_guard lock((*ptr)->mu);
        (*ptr)->done = true;
      }
      (*ptr)->cv.notify_all();
      delete ptr;
    });
    std::unique_lock lock(barrier->mu);
    return barrier->cv.wait_for(lock, kDefaultTimeout,
                                [&] { return barrier->done; });
  }

  bool WaitUntilExited() {
    std::unique_lock lock(harness_->mu);
    return harness_->cv.wait_for(lock, kDefaultTimeout,
                                 [&] { return harness_->exited; });
  }

  void StopAndJoinIfRunning() {
    ReleaseBlock();
    if (worker_.joinable()) {
      TestQueueApplication* app_to_stop = nullptr;
      {
        std::lock_guard lock(harness_->mu);
        if (!harness_->destroying && !harness_->exited && harness_->app) {
          app_to_stop = harness_->app;
          ++harness_->active_external_calls;
        }
      }
      if (app_to_stop) {
        app_to_stop->Stop(0);
        {
          std::lock_guard lock(harness_->mu);
          --harness_->active_external_calls;
        }
        harness_->cv.notify_all();
      }
      worker_.join();
    }
  }

  int StopCallCount() {
    std::lock_guard lock(harness_->mu);
    return harness_->stop_calls;
  }

  std::vector<SbEventType> DispatchedEvents() {
    std::lock_guard lock(harness_->mu);
    return harness_->dispatched_events;
  }

  std::vector<Application::State> StatesAtStopCall() {
    std::lock_guard lock(harness_->mu);
    return harness_->states_at_stop_call;
  }

  Application::State CurrentAppState() {
    std::lock_guard lock(harness_->mu);
    return harness_->app ? harness_->last_state : Application::kStateStopped;
  }

  int ExitCode() {
    std::lock_guard lock(harness_->mu);
    return harness_->exit_code;
  }

  std::unique_ptr<InProcessHarnessState> harness_;
  FreezeDoneStopHandler prev_stop_handler_ = nullptr;
  std::array<struct sigaction, std::size(kSuspendSignals)>
      saved_suspend_actions_{};
  size_t saved_suspend_action_count_ = 0;
  std::unique_ptr<Application::ScopedInstanceResetForTesting>
      scoped_instance_reset_;
  std::thread worker_;
};

// Baseline: a normal freeze with no competing Focus or Stop transitions
// through Blur -> Conceal -> Freeze and invokes the stop handler once after
// reaching kStateFrozen.
TEST_F(SystemRequestFreezeTest, NormalFreezeInvokesStopHandlerOnceAfterFrozen) {
  StartApp();

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 1);
  EXPECT_EQ(CurrentAppState(), Application::kStateFrozen);
  EXPECT_THAT(StatesAtStopCall(), ElementsAre(Application::kStateFrozen));
  const auto events = DispatchedEvents();
  EXPECT_THAT(events, Contains(kSbEventTypeBlur));
  EXPECT_THAT(events, Contains(kSbEventTypeConceal));
  EXPECT_THAT(events, Contains(kSbEventTypeFreeze));

  // Verify the application still resumes cleanly afterward.
  Application::Get()->Focus(nullptr, nullptr);
  ASSERT_TRUE(WaitUntilQueueDrained());
  EXPECT_EQ(CurrentAppState(), Application::kStateStarted);
}

// Fast SIGCONT (Focus) arriving while Blur is in flight must suppress
// FreezeDone's SIGSTOP so the queued Focus transition runs immediately.
TEST_F(SystemRequestFreezeTest, FocusDuringBlurSuppressesStopAndResumes) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeBlur);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Focus(nullptr, nullptr);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0)
      << "FreezeDone() must not stop the process when Focus is already queued";
  EXPECT_EQ(CurrentAppState(), Application::kStateStarted);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeFocus));
}

// Fast SIGCONT (Focus) arriving during Conceal (e.g., GPU/video hardware
// teardown) must suppress FreezeDone's SIGSTOP.
TEST_F(SystemRequestFreezeTest, FocusDuringConcealSuppressesStopAndResumes) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeConceal);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Focus(nullptr, nullptr);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0)
      << "FreezeDone() must not stop the process when Focus arrived during "
         "Conceal";
  EXPECT_EQ(CurrentAppState(), Application::kStateStarted);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeFocus));
}

// SIGCONT (Focus) arriving during a slow Freeze callback (e.g., renderer GC/JS
// stall or cookie flush WaitForAck) must suppress FreezeDone's SIGSTOP.
TEST_F(SystemRequestFreezeTest,
       FocusDuringFreezeStallSuppressesStopAndResumes) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeFreeze);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Focus(nullptr, nullptr);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0)
      << "FreezeDone() must not stop the process when Focus arrived during a "
         "Freeze stall";
  EXPECT_EQ(CurrentAppState(), Application::kStateStarted);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeFocus));
}

// SIGPWR (Stop) arriving right after SIGTSTP must not be blocked by
// FreezeDone's SIGSTOP before kSbEventTypeStop can be dequeued.
TEST_F(SystemRequestFreezeTest,
       StopDuringFreezeSuppressesStopHandlerAndExitsCleanly) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeFreeze);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Stop(0);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilExited());
  worker_.join();

  EXPECT_EQ(StopCallCount(), 0)
      << "FreezeDone() must not stop the process when Stop is already queued";
  EXPECT_EQ(ExitCode(), 0);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeStop));
}

// SIGTSTP delivered while state() is kStateUnstarted causes
// DispatchAndDelete() to return early, so FreezeDone() must not fire SIGSTOP.
TEST_F(SystemRequestFreezeTest, FreezeWhileUnstartedDoesNotInvokeStopHandler) {
  StartApp(/*start_immediate=*/false);
  ASSERT_TRUE(WaitUntilQueueDrained());
  ASSERT_EQ(CurrentAppState(), Application::kStateUnstarted);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0)
      << "FreezeDone() must not stop an unstarted application";
  EXPECT_EQ(CurrentAppState(), Application::kStateUnstarted);
}

// SIGTSTP queued while Stop() is already tearing down remains in
// QueueApplication::event_queue_ until ~EventQueue() deletes it; ~Event() must
// not fire FreezeDone() -> SIGSTOP during shutdown teardown.
TEST_F(SystemRequestFreezeTest,
       QueuedFreezeAfterStopDoesNotInvokeStopHandlerOnTeardown) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeStop);

  Application::Get()->Stop(0);
  ASSERT_TRUE(WaitUntilBlocked());

  // Enqueues Event(kSbEventTypeFreeze, NULL, &FreezeDone) behind Stop.
  SbSystemRequestFreeze();
  ReleaseBlock();

  ASSERT_TRUE(WaitUntilExited());
  worker_.join();

  EXPECT_EQ(StopCallCount(), 0)
      << "Draining an un-dispatched Freeze event during ~QueueApplication() "
         "must not invoke FreezeDone()";
  EXPECT_EQ(ExitCode(), 0);
}

// A second SIGTSTP while already kStateFrozen returns early in
// DispatchAndDelete() without transitioning; ~Event() must not fire a second
// SIGSTOP.
TEST_F(SystemRequestFreezeTest,
       DuplicateFreezeWhileAlreadyFrozenDoesNotInvokeSecondStop) {
  StartApp();

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilQueueDrained());
  ASSERT_EQ(StopCallCount(), 1);
  ASSERT_EQ(CurrentAppState(), Application::kStateFrozen);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 1)
      << "Duplicate Freeze while already kStateFrozen must not invoke "
         "FreezeDone() again";
}

// Freeze #1 -> Focus -> Freeze #2 queued while Freeze #1 is in flight:
// Freeze #1 must skip stopping so Focus runs, and Freeze #2 must still stop.
TEST_F(SystemRequestFreezeTest,
       FreezeThenFocusThenSecondFreezeStopsOnlyOnSecondFreeze) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeFreeze);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Focus(nullptr, nullptr);
  SbSystemRequestFreeze();
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 1);
  EXPECT_EQ(CurrentAppState(), Application::kStateFrozen);
  EXPECT_THAT(StatesAtStopCall(), ElementsAre(Application::kStateFrozen));
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeFocus));
}

// Unfreeze arriving during an in-flight Freeze must suppress FreezeDone's stop.
TEST_F(SystemRequestFreezeTest, UnfreezeDuringFreezeSuppressesStop) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeFreeze);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Unfreeze(nullptr, nullptr);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0);
  EXPECT_EQ(CurrentAppState(), Application::kStateConcealed);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeUnfreeze));
}

// Reveal arriving during an in-flight Freeze must suppress FreezeDone's stop.
TEST_F(SystemRequestFreezeTest, RevealDuringFreezeSuppressesStop) {
  StartApp();
  ArmBlockOnEvent(kSbEventTypeFreeze);

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilBlocked());

  Application::Get()->Reveal(nullptr, nullptr);
  ReleaseBlock();
  ASSERT_TRUE(WaitUntilQueueDrained());

  EXPECT_EQ(StopCallCount(), 0);
  EXPECT_EQ(CurrentAppState(), Application::kStateBlurred);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeReveal));
}

// Calling Stop() re-entrantly from inside the kSbEventTypeFreeze callback on
// the main Starboard thread must suppress FreezeDone's stop and exit cleanly.
TEST_F(SystemRequestFreezeTest,
       ReentrantStopInsideFreezeCallbackSuppressesStopHandler) {
  StartApp();
  {
    std::lock_guard lock(harness_->mu);
    harness_->stop_on_freeze_callback = true;
  }

  SbSystemRequestFreeze();
  ASSERT_TRUE(WaitUntilExited());
  worker_.join();

  EXPECT_EQ(StopCallCount(), 0);
  EXPECT_EQ(ExitCode(), 0);
  EXPECT_THAT(DispatchedEvents(), Contains(kSbEventTypeStop));
}

// A Freeze enqueued while a wake/stop signal handler is still running (holding
// ScopedWakeOrStopSignal, e.g. during LogSignalCaught before Focus/Stop is
// injected) must not suspend the process and wedge the signal handler thread.
TEST_F(SystemRequestFreezeTest,
       FreezeDuringPendingWakeSignalGuardSuppressesStop) {
  StartApp();
  {
    Application::ScopedWakeOrStopSignal guard(Application::Get());
    SbSystemRequestFreeze();
    ASSERT_TRUE(WaitUntilQueueDrained());
    EXPECT_EQ(StopCallCount(), 0);
    EXPECT_EQ(CurrentAppState(), Application::kStateFrozen);
    Application::Get()->Focus(nullptr, nullptr);
  }
  ASSERT_TRUE(WaitUntilQueueDrained());
  EXPECT_EQ(StopCallCount(), 0);
  EXPECT_EQ(CurrentAppState(), Application::kStateStarted);
}

// Handing off a wake request via ScopedWakeOrStopSignal::Focus() releases the
// guard's pending count inside lifecycle_inject_mutex_, so a subsequent Freeze
// must still invoke the stop handler even before ~ScopedWakeOrStopSignal runs.
TEST_F(SystemRequestFreezeTest,
       ScopedWakeOrStopSignalHandoffAllowsSubsequentFreezeToStop) {
  StartApp();
  {
    Application::ScopedWakeOrStopSignal guard(Application::Get());
    guard.Focus(nullptr, nullptr);
    SbSystemRequestFreeze();
    ASSERT_TRUE(WaitUntilQueueDrained());
    EXPECT_EQ(StopCallCount(), 1);
    EXPECT_EQ(CurrentAppState(), Application::kStateFrozen);
  }
}

// -----------------------------------------------------------------------------
// Layer 2: Real-POSIX-signal subprocess tests (InstallSuspendSignalHandlers,
// SignalHandlTh, SIGTSTP/SIGCONT/SIGPWR, and real raise(SIGSTOP)).
// -----------------------------------------------------------------------------

class ScopedFd {
 public:
  ScopedFd() = default;
  explicit ScopedFd(int fd) : fd_(fd) {}
  ~ScopedFd() { Reset(); }

  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;

  int get() const { return fd_; }

  void Reset(int new_fd = -1) {
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = new_fd;
  }

 private:
  int fd_ = -1;
};

class ScopedChildProcess {
 public:
  ScopedChildProcess() = default;
  explicit ScopedChildProcess(pid_t pid) : pid_(pid) {}
  ~ScopedChildProcess() { KillAndReap(); }

  ScopedChildProcess(const ScopedChildProcess&) = delete;
  ScopedChildProcess& operator=(const ScopedChildProcess&) = delete;

  pid_t pid() const { return pid_; }
  bool reaped() const { return reaped_; }

  void MarkReaped() { reaped_ = true; }

  void KillAndReap() {
    if (pid_ <= 0 || reaped_) {
      return;
    }
    // Always SIGCONT before SIGKILL so a stopped child cannot linger in T state
    // even on unusual kernel/ptrace configurations.
    ::kill(pid_, SIGCONT);
    ::kill(pid_, SIGKILL);
    int status = 0;
    while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
    }
    reaped_ = true;
  }

 private:
  pid_t pid_ = -1;
  bool reaped_ = false;
};

struct ChildObservation {
  bool got_byte = false;
  char byte = 0;
  bool stopped = false;
  int stop_signal = 0;
  bool exited = false;
  int exit_code = -1;
  bool signaled = false;
  int term_signal = 0;
  bool timed_out = false;
  std::string observed_bytes;
};

class SuspendSignalsFreezeRaceTest : public ::testing::Test {
 protected:
  static std::string HelperBinaryPath() {
    char exe_path[PATH_MAX];
    const ssize_t len =
        ::readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (len <= 0) {
      return "";
    }
    exe_path[len] = '\0';
    std::string path(exe_path);
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
      return "suspend_signals_test_helper";
    }
    return path.substr(0, slash + 1) + "suspend_signals_test_helper";
  }

  void SpawnHelper(const std::string& mode,
                   bool install_crash_signals = false) {
    const std::string helper_path = HelperBinaryPath();
    ASSERT_FALSE(helper_path.empty());
    ASSERT_EQ(::access(helper_path.c_str(), X_OK), 0)
        << "Missing helper binary: " << helper_path;

    int status_pipe[2] = {-1, -1};
    int release_pipe[2] = {-1, -1};
    ASSERT_EQ(::pipe(status_pipe), 0);
    ASSERT_EQ(::pipe(release_pipe), 0);

    // Keep parent ends FD_CLOEXEC; leave child ends inheritable across exec.
    ASSERT_EQ(::fcntl(status_pipe[0], F_SETFD, FD_CLOEXEC), 0);
    ASSERT_EQ(::fcntl(release_pipe[1], F_SETFD, FD_CLOEXEC), 0);
    ASSERT_EQ(::fcntl(status_pipe[1], F_SETFD, 0), 0);
    ASSERT_EQ(::fcntl(release_pipe[0], F_SETFD, 0), 0);

    status_read_fd_.Reset(status_pipe[0]);
    release_write_fd_.Reset(release_pipe[1]);
    ScopedFd child_status_fd(status_pipe[1]);
    ScopedFd child_release_fd(release_pipe[0]);

    // Reset the parent's blocked signal mask and installed signal handlers so
    // the helper starts with pristine POSIX signal state (starboard_unittests
    // itself runs under SbRunStarboardMain -> InstallSuspendSignalHandlers).
    posix_spawnattr_t attr;
    ASSERT_EQ(::posix_spawnattr_init(&attr), 0);
    sigset_t empty_mask;
    ::sigemptyset(&empty_mask);
    sigset_t default_sigs;
    ::sigemptyset(&default_sigs);
    for (int sig : kSuspendSignals) {
      ::sigaddset(&default_sigs, sig);
    }
    for (int sig : {SIGHUP, SIGINT, SIGTERM}) {
      ::sigaddset(&default_sigs, sig);
    }
    ASSERT_EQ(::posix_spawnattr_setsigmask(&attr, &empty_mask), 0);
    ASSERT_EQ(::posix_spawnattr_setsigdefault(&attr, &default_sigs), 0);
    ASSERT_EQ(::posix_spawnattr_setflags(
                  &attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF),
              0);

    std::string mode_arg = "--mode=" + mode;
    std::string status_arg =
        "--status-fd=" + std::to_string(child_status_fd.get());
    std::string release_arg =
        "--release-fd=" + std::to_string(child_release_fd.get());
    std::string install_crash_arg = "--install-crash-signals";

    std::vector<char*> argv = {
        const_cast<char*>(helper_path.c_str()),
        const_cast<char*>(mode_arg.c_str()),
        const_cast<char*>(status_arg.c_str()),
        const_cast<char*>(release_arg.c_str()),
    };
    if (install_crash_signals) {
      argv.push_back(const_cast<char*>(install_crash_arg.c_str()));
    }
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int spawn_rc = ::posix_spawn(&pid, helper_path.c_str(), nullptr,
                                       &attr, argv.data(), environ);
    ::posix_spawnattr_destroy(&attr);
    ASSERT_EQ(spawn_rc, 0) << "posix_spawn failed: " << strerror(spawn_rc);

    child_ = std::make_unique<ScopedChildProcess>(pid);
  }

  void ReleaseChild() {
    const char go = 'G';
    while (true) {
      const ssize_t rc = ::write(release_write_fd_.get(), &go, 1);
      if (rc == 1) {
        return;
      }
      if (rc < 0 && errno == EINTR) {
        continue;
      }
      FAIL() << "Failed writing release byte to child: " << strerror(errno);
      return;
    }
  }

  // Polls the child's status pipe and waitpid(..., WUNTRACED | WNOHANG) until
  // |expected_byte| is observed, the child stops/exits, or |timeout| expires.
  // Pass |expected_byte| == '\0' to wait for clean exit or stop.
  ChildObservation WaitForByteOrStateChange(
      char expected_byte,
      std::chrono::milliseconds timeout = kDefaultTimeout) {
    ChildObservation obs;
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    while (std::chrono::steady_clock::now() < deadline) {
      // Drain any already-buffered status bytes first so a byte emitted right
      // before exit is not missed.
      while (status_read_fd_.get() >= 0) {
        struct pollfd pfd = {status_read_fd_.get(), POLLIN, 0};
        const int prc = ::poll(&pfd, 1, 0);
        if (prc <= 0 || !(pfd.revents & POLLIN)) {
          break;
        }
        char ch = 0;
        const ssize_t rrc = ::read(status_read_fd_.get(), &ch, 1);
        if (rrc == 1) {
          obs.observed_bytes.push_back(ch);
          if (expected_byte != '\0' && ch == expected_byte) {
            obs.got_byte = true;
            obs.byte = ch;
            return obs;
          }
        } else {
          break;
        }
      }

      if (child_ && !child_->reaped()) {
        int status = 0;
        const pid_t wrc =
            ::waitpid(child_->pid(), &status, WUNTRACED | WNOHANG);
        if (wrc == child_->pid()) {
          if (WIFSTOPPED(status)) {
            obs.stopped = true;
            obs.stop_signal = WSTOPSIG(status);
            return obs;
          }
          if (WIFEXITED(status)) {
            child_->MarkReaped();
            obs.exited = true;
            obs.exit_code = WEXITSTATUS(status);
            return obs;
          }
          if (WIFSIGNALED(status)) {
            child_->MarkReaped();
            obs.signaled = true;
            obs.term_signal = WTERMSIG(status);
            return obs;
          }
        }
      }

      if (status_read_fd_.get() >= 0) {
        struct pollfd pfd = {status_read_fd_.get(), POLLIN, 0};
        ::poll(&pfd, 1, 10);
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }

    obs.timed_out = true;
    return obs;
  }

  ScopedFd status_read_fd_;
  ScopedFd release_write_fd_;
  std::unique_ptr<ScopedChildProcess> child_;
};

// Baseline: normal SIGTSTP stops the child in SIGSTOP, SIGCONT resumes it to
// Focus, and SIGPWR exits cleanly.
TEST_F(SuspendSignalsFreezeRaceTest, NormalSigTstpStopsChildAndSigContResumes) {
  SpawnHelper("normal");
  auto started = WaitForByteOrStateChange('S');
  ASSERT_TRUE(started.got_byte)
      << "Helper failed to start (bytes=" << started.observed_bytes << ")";

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);
  auto frozen = WaitForByteOrStateChange('\0');
  ASSERT_TRUE(frozen.stopped)
      << "Expected child to stop in SIGSTOP after SIGTSTP (exited="
      << frozen.exited << ", timed_out=" << frozen.timed_out
      << ", bytes=" << frozen.observed_bytes << ")";
  EXPECT_EQ(frozen.stop_signal, SIGSTOP);

  ASSERT_EQ(::kill(child_->pid(), SIGCONT), 0);
  auto resumed = WaitForByteOrStateChange('F');
  ASSERT_TRUE(resumed.got_byte)
      << "Expected child to resume to Focus after SIGCONT (stopped="
      << resumed.stopped << ", exited=" << resumed.exited
      << ", timed_out=" << resumed.timed_out
      << ", bytes=" << resumed.observed_bytes << ")";

  ASSERT_EQ(::kill(child_->pid(), SIGPWR), 0);
  auto exited = WaitForByteOrStateChange('\0');
  ASSERT_TRUE(exited.exited);
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGCONT arriving while kSbEventTypeFreeze is still executing must resume
// cleanly instead of leaving the process wedged in kernel T state (SIGSTOP).
TEST_F(SuspendSignalsFreezeRaceTest,
       SigContDuringFreezeDoesNotLeaveProcessStopped) {
  SpawnHelper("block_on_freeze");
  ASSERT_TRUE(WaitForByteOrStateChange('S').got_byte);

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('B').got_byte)
      << "Child did not enter kSbEventTypeFreeze";

  ASSERT_EQ(::kill(child_->pid(), SIGCONT), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('q').got_byte)
      << "SignalHandlTh did not enqueue Focus after SIGCONT";

  ReleaseChild();

  auto resumed = WaitForByteOrStateChange('F');
  EXPECT_FALSE(resumed.stopped)
      << "Child unexpectedly entered stopped state (signal "
      << resumed.stop_signal << ") instead of resuming queued SIGCONT (bytes="
      << resumed.observed_bytes << ")";
  ASSERT_TRUE(resumed.got_byte)
      << "Child did not dispatch Focus after SIGCONT (bytes="
      << resumed.observed_bytes << ")";

  ASSERT_EQ(::kill(child_->pid(), SIGPWR), 0);
  auto exited = WaitForByteOrStateChange('\0');
  ASSERT_TRUE(exited.exited);
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGPWR arriving while kSbEventTypeFreeze is still executing must allow the
// process to exit cleanly instead of stopping in SIGSTOP.
TEST_F(SuspendSignalsFreezeRaceTest, SigPwrDuringFreezeExitsInsteadOfStopping) {
  SpawnHelper("block_on_freeze");
  ASSERT_TRUE(WaitForByteOrStateChange('S').got_byte);

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('B').got_byte)
      << "Child did not enter kSbEventTypeFreeze";

  ASSERT_EQ(::kill(child_->pid(), SIGPWR), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('p').got_byte)
      << "SignalHandlTh did not enqueue Stop after SIGPWR";

  ReleaseChild();

  auto exited = WaitForByteOrStateChange('\0');
  EXPECT_FALSE(exited.stopped)
      << "Child unexpectedly entered stopped state (signal "
      << exited.stop_signal
      << ") instead of processing queued SIGPWR shutdown (bytes="
      << exited.observed_bytes << ")";
  ASSERT_TRUE(exited.exited)
      << "Child did not exit cleanly after SIGPWR (timed_out="
      << exited.timed_out << ", bytes=" << exited.observed_bytes << ")";
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGTSTP delivered while the application is still in kStateUnstarted must not
// put the process into SIGSTOP.
TEST_F(SuspendSignalsFreezeRaceTest, SigTstpWhileUnstartedDoesNotStopProcess) {
  SpawnHelper("unstarted");
  ASSERT_TRUE(WaitForByteOrStateChange('U').got_byte)
      << "Helper did not reach unstarted RunLoop";

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);

  // 'd' is emitted by HelperQueueApplication::DispatchNextEvent() once the
  // kSbEventTypeFreeze event and its ~Event() destructor finish without
  // stopping the process.
  auto dispatched = WaitForByteOrStateChange('d');
  EXPECT_FALSE(dispatched.stopped)
      << "Unstarted child unexpectedly entered stopped state (signal "
      << dispatched.stop_signal
      << ") on SIGTSTP (bytes=" << dispatched.observed_bytes << ")";
  ASSERT_TRUE(dispatched.got_byte)
      << "Unstarted child did not finish dispatching Freeze (timed_out="
      << dispatched.timed_out << ", bytes=" << dispatched.observed_bytes << ")";

  ASSERT_EQ(::kill(child_->pid(), SIGPWR), 0);
  auto exited = WaitForByteOrStateChange('\0');
  ASSERT_TRUE(exited.exited);
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGCONT arriving while kSbEventTypeConceal is still executing (before
// entering kSbEventTypeFreeze) must resume cleanly instead of leaving the child
// wedged in SIGSTOP.
TEST_F(SuspendSignalsFreezeRaceTest,
       SigContDuringConcealDoesNotLeaveProcessStopped) {
  SpawnHelper("block_on_conceal");
  ASSERT_TRUE(WaitForByteOrStateChange('S').got_byte);

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('B').got_byte)
      << "Child did not enter kSbEventTypeConceal";

  ASSERT_EQ(::kill(child_->pid(), SIGCONT), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('q').got_byte)
      << "SignalHandlTh did not enqueue Focus after SIGCONT";

  ReleaseChild();

  auto resumed = WaitForByteOrStateChange('F');
  EXPECT_FALSE(resumed.stopped)
      << "Child unexpectedly entered stopped state (signal "
      << resumed.stop_signal
      << ") instead of resuming SIGCONT queued during Conceal (bytes="
      << resumed.observed_bytes << ")";
  ASSERT_TRUE(resumed.got_byte)
      << "Child did not dispatch Focus after SIGCONT (timed_out="
      << resumed.timed_out << ", bytes=" << resumed.observed_bytes << ")";

  ASSERT_EQ(::kill(child_->pid(), SIGPWR), 0);
  auto exited = WaitForByteOrStateChange('\0');
  ASSERT_TRUE(exited.exited);
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGTERM handled synchronously while kSbEventTypeFreeze is still executing
// must allow the process to exit cleanly instead of stopping in SIGSTOP.
TEST_F(SuspendSignalsFreezeRaceTest,
       SigTermDuringFreezeExitsInsteadOfStopping) {
  SpawnHelper("block_on_freeze", /*install_crash_signals=*/true);
  ASSERT_TRUE(WaitForByteOrStateChange('S').got_byte);

  ASSERT_EQ(::kill(child_->pid(), SIGTSTP), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('B').got_byte)
      << "Child did not enter kSbEventTypeFreeze";

  ASSERT_EQ(::kill(child_->pid(), SIGTERM), 0);
  ASSERT_TRUE(WaitForByteOrStateChange('p').got_byte)
      << "Stop handler did not enqueue Stop after SIGTERM";

  ReleaseChild();

  auto exited = WaitForByteOrStateChange('\0');
  EXPECT_FALSE(exited.stopped)
      << "Child unexpectedly entered stopped state (signal "
      << exited.stop_signal
      << ") instead of processing queued SIGTERM shutdown (bytes="
      << exited.observed_bytes << ")";
  ASSERT_TRUE(exited.exited)
      << "Child did not exit cleanly after SIGTERM (timed_out="
      << exited.timed_out << ", bytes=" << exited.observed_bytes << ")";
  EXPECT_EQ(exited.exit_code, 0);
}

// SIGHUP, SIGINT, and SIGTERM must be blocked on the main and worker threads
// and dispatched synchronously on SignalHandlTh even without
// InstallCrashSignalHandlers().
TEST_F(SuspendSignalsFreezeRaceTest,
       StopSignalsBlockedAndDispatchedOnSignalThread) {
  for (int sig : {SIGHUP, SIGINT, SIGTERM}) {
    SCOPED_TRACE(sig);
    SpawnHelper("verify_stop_thread", /*install_crash_signals=*/false);
    ASSERT_TRUE(WaitForByteOrStateChange('M').got_byte)
        << "Stop signals were not blocked on main and worker threads";
    ASSERT_TRUE(WaitForByteOrStateChange('S').got_byte);

    ASSERT_EQ(::kill(child_->pid(), sig), 0);
    auto on_signal_thread = WaitForByteOrStateChange('t');
    EXPECT_TRUE(on_signal_thread.got_byte)
        << "Stop signal " << sig
        << " was not dispatched on SignalHandlTh (bytes="
        << on_signal_thread.observed_bytes << ")";

    auto exited = WaitForByteOrStateChange('\0');
    EXPECT_FALSE(exited.stopped);
    ASSERT_TRUE(exited.exited) << "Child did not exit cleanly after signal "
                               << sig << " (timed_out=" << exited.timed_out
                               << ", bytes=" << exited.observed_bytes << ")";
    EXPECT_EQ(exited.exit_code, 0);
  }
}

}  // namespace
}  // namespace starboard
