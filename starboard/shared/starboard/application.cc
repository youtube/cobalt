// Copyright 2015 The Cobalt Authors. All Rights Reserved.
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

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>

#include "starboard/common/check_op.h"
#include "starboard/common/command_line.h"
#include "starboard/common/log.h"
#include "starboard/common/string.h"
#include "starboard/configuration.h"
#include "starboard/event.h"
#include "starboard/shared/starboard/app_lifecycle_lookup.h"
#include "starboard/shared/starboard/app_lifecycle_types.h"

namespace starboard {

namespace {

const char kPreloadSwitch[] = "preload";
const char kLinkSwitch[] = "link";
const char kMinLogLevel[] = "min_log_level";
// Opt-in switch to route application lifecycle transitions through the
// Lean-verified lookup tables instead of the legacy switch statements.
const char kUseVerifiedAppLifecycleSwitch[] = "use_verified_app_lifecycle";
// Chromium's base/base_switches.h "--v". Positive numbers are equivalent to
// debug (0), info, warning, error, fatal. Note that Starboard has no debug;
// levels start at kSbLogPriorityInfo which is a 1.
const char kV[] = "v";

static_assert(Application::kStateUnstarted == app_lifecycle::kUnstarted);
static_assert(Application::kStateStarted == app_lifecycle::kStarted);
static_assert(Application::kStateBlurred == app_lifecycle::kBlurred);
static_assert(Application::kStateConcealed == app_lifecycle::kConcealed);
static_assert(Application::kStateFrozen == app_lifecycle::kFrozen);
static_assert(Application::kStateStopped == app_lifecycle::kStopped);

static_assert(kSbEventTypePreload == app_lifecycle::kPreload);
static_assert(kSbEventTypeStart == app_lifecycle::kStart);
static_assert(kSbEventTypeBlur == app_lifecycle::kBlur);
static_assert(kSbEventTypeFocus == app_lifecycle::kFocus);
static_assert(kSbEventTypeConceal == app_lifecycle::kConceal);
static_assert(kSbEventTypeReveal == app_lifecycle::kReveal);
static_assert(kSbEventTypeFreeze == app_lifecycle::kFreeze);
static_assert(kSbEventTypeUnfreeze == app_lifecycle::kUnfreeze);
static_assert(kSbEventTypeStop == app_lifecycle::kStop);

constexpr app_lifecycle::State ToLifecycleState(Application::State state) {
  return static_cast<app_lifecycle::State>(state);
}

constexpr std::optional<app_lifecycle::Event> ToLifecycleEvent(
    SbEventType type) {
  const int value = static_cast<int>(type);
  if (value < 0 || value >= app_lifecycle::kEventCount) {
    return std::nullopt;
  }
  return static_cast<app_lifecycle::Event>(value);
}

bool UseVerifiedAppLifecycle(const CommandLine* command_line) {
  return command_line &&
         command_line->HasSwitch(kUseVerifiedAppLifecycleSwitch);
}

void DeleteStartData(void* data) {
  SbEventStartData* start_data = static_cast<SbEventStartData*>(data);
  if (start_data) {
    delete[] start_data->argument_values;
  }
  delete start_data;
}

// The single application instance.
std::atomic<Application*> g_instance = nullptr;

// The next event ID to use for Schedule().
volatile std::atomic<int32_t> g_next_event_id{0};

}  // namespace

Application::Application(SbEventHandleCallback sb_event_handle_callback)
    : sb_event_handle_callback_(sb_event_handle_callback),
      error_level_(0),
      start_link_(nullptr),
      state_(kStateUnstarted) {
  SB_CHECK(sb_event_handle_callback_)
      << "sb_event_handle_callback_ has not been set.";
  Application* expected = nullptr;
  SB_CHECK(g_instance.compare_exchange_strong(expected,
                                              /*desired=*/this,
                                              std::memory_order_acq_rel));
}

Application::~Application() {
  Application* expected = this;
  SB_CHECK(g_instance.compare_exchange_strong(expected, /*desired=*/nullptr,
                                              std::memory_order_acq_rel));
  free(start_link_);
}

Application* Application::Get() {
  Application* instance = g_instance.load(std::memory_order_acquire);
  SB_CHECK(instance);
  return instance;
}

Application* Application::GetIfExists() {
  return g_instance.load(std::memory_order_acquire);
}

Application::ScopedInstanceResetForTesting::ScopedInstanceResetForTesting()
    : saved_instance_(g_instance.exchange(nullptr, std::memory_order_acq_rel)) {
}

Application::ScopedInstanceResetForTesting::~ScopedInstanceResetForTesting() {
  Application* expected = nullptr;
  SB_CHECK(g_instance.compare_exchange_strong(expected, saved_instance_,
                                              std::memory_order_acq_rel));
}

int Application::Run(CommandLine command_line, const char* link_data) {
  Initialize();
  command_line_.reset(new CommandLine(command_line));
  if (link_data) {
    SetStartLink(link_data);
  }

  return RunLoop();
}

int Application::Run(CommandLine command_line) {
  Initialize();
  command_line_.reset(new CommandLine(command_line));

  if (command_line_->HasSwitch(kLinkSwitch)) {
    std::string value = command_line_->GetSwitchValue(kLinkSwitch);
    if (!value.empty()) {
      SetStartLink(value.c_str());
    }
  }

  // kMinLogLevel should take priority over kV if both are defined.
  if (command_line_->HasSwitch(kMinLogLevel)) {
    SetMinLogLevel(
        StringToLogLevel(command_line_->GetSwitchValue(kMinLogLevel)));
  } else if (command_line_->HasSwitch(kV)) {
    SetMinLogLevel(
        ChromiumIntToStarboardLogLevel(command_line_->GetSwitchValue(kV)));
  } else {
#if SB_LOGGING_IS_OFFICIAL_BUILD
    SetMinLogLevel(SB_LOG_FATAL);
#else
    SetMinLogLevel(SB_LOG_INFO);
#endif
  }

  return RunLoop();
}

const CommandLine* Application::GetCommandLine() {
  return command_line_.get();
}

void Application::Blur(void* context, EventHandledCallback callback) {
  Inject(new Event(kSbEventTypeBlur, context, callback));
}

void Application::Focus(void* context, EventHandledCallback callback) {
  InjectWakeOrStop(new Event(kSbEventTypeFocus, context, callback));
}

void Application::Conceal(void* context, EventHandledCallback callback) {
  Inject(new Event(kSbEventTypeConceal, context, callback));
}

void Application::Reveal(void* context, EventHandledCallback callback) {
  InjectWakeOrStop(new Event(kSbEventTypeReveal, context, callback));
}

void Application::Freeze(void* context, EventHandledCallback callback) {
  Event* event = new Event(kSbEventTypeFreeze, context, callback);
  std::lock_guard lock(lifecycle_inject_mutex_);
  event->wake_or_stop_epoch =
      wake_or_stop_epoch_.load(std::memory_order_seq_cst);
  Inject(event);
}

void Application::Unfreeze(void* context, EventHandledCallback callback) {
  InjectWakeOrStop(new Event(kSbEventTypeUnfreeze, context, callback));
}

void Application::Stop(int error_level) {
  Event* event = new Event(kSbEventTypeStop, NULL, NULL);
  event->error_level = error_level;
  InjectWakeOrStop(event);
}

bool Application::ShouldSuspendAfterFreeze() const {
  if (!IsCurrentThread() || state_ != kStateFrozen ||
      !active_freeze_epoch_.has_value()) {
    return false;
  }
  // Read pending_wake_or_stop_injects_ before wake_or_stop_epoch_ (reverse of
  // InjectWakeOrStop's write order) under seq_cst so no concurrent
  // Unfreeze/Reveal/Focus/Stop can slip between the two loads.
  if (pending_wake_or_stop_injects_.load(std::memory_order_seq_cst) != 0) {
    return false;
  }
  return wake_or_stop_epoch_.load(std::memory_order_seq_cst) ==
         *active_freeze_epoch_;
}

Application::ScopedWakeOrStopSignal::ScopedWakeOrStopSignal(Application* app)
    : app_(app) {
  if (app_) {
    app_->pending_wake_or_stop_injects_.fetch_add(1, std::memory_order_seq_cst);
  }
}

Application::ScopedWakeOrStopSignal::~ScopedWakeOrStopSignal() {
  if (app_) {
    app_->pending_wake_or_stop_injects_.fetch_sub(1, std::memory_order_seq_cst);
  }
}

void Application::ScopedWakeOrStopSignal::Focus(void* context,
                                                EventHandledCallback callback) {
  if (Application* app = app_) {
    app_ = nullptr;
    app->InjectWakeOrStop(new Event(kSbEventTypeFocus, context, callback),
                          /*adopt_pending_count=*/true);
  }
}

void Application::ScopedWakeOrStopSignal::Stop(int error_level) {
  if (Application* app = app_) {
    app_ = nullptr;
    Event* event = new Event(kSbEventTypeStop, NULL, NULL);
    event->error_level = error_level;
    app->InjectWakeOrStop(event, /*adopt_pending_count=*/true);
  }
}

void Application::InjectWakeOrStop(Event* event, bool adopt_pending_count) {
  if (!adopt_pending_count) {
    pending_wake_or_stop_injects_.fetch_add(1, std::memory_order_seq_cst);
  }
  std::lock_guard lock(lifecycle_inject_mutex_);
  Inject(event);
  wake_or_stop_epoch_.fetch_add(1, std::memory_order_seq_cst);
  pending_wake_or_stop_injects_.fetch_sub(1, std::memory_order_seq_cst);
}

void Application::Link(const char* link_data) {
  SB_CHECK(link_data) << "You must call Link with link_data.";
  Inject(new Event(kSbEventTypeLink, strdup(link_data), free));
}

void Application::InjectLowMemoryEvent() {
  Inject(new Event(kSbEventTypeLowMemory, NULL, NULL));
}

void Application::InjectOsNetworkDisconnectedEvent() {
  Inject(new Event(kSbEventTypeOsNetworkDisconnected, NULL, NULL));
}

void Application::InjectOsNetworkConnectedEvent() {
  Inject(new Event(kSbEventTypeOsNetworkConnected, NULL, NULL));
}

void Application::InjectDateTimeConfigurationChangedEvent() {
  Inject(new Event(kSbEventDateTimeConfigurationChanged, NULL, NULL));
}

void Application::InjectAccessibilityTextToSpeechSettingsChangedEvent(
    bool enabled) {
  bool* enabled_data = new bool(enabled);
  Inject(new Event(kSbEventTypeAccessibilityTextToSpeechSettingsChanged,
                   enabled_data, &DeleteDestructor<bool>));
}

void Application::InjectCaptionSettingsChangedEvent() {
  Inject(
      new Event(kSbEventTypeAccessibilityCaptionSettingsChanged, NULL, NULL));
}

void Application::WindowSizeChanged(void* context,
                                    EventHandledCallback callback) {
  Inject(new Event(kSbEventTypeWindowSizeChanged, context, callback));
}

SbEventId Application::Schedule(SbEventCallback callback,
                                void* context,
                                int64_t delay) {
  SbEventId id = ++g_next_event_id;
  InjectTimedEvent(new TimedEvent(id, callback, context, delay));
  return id;
}

void Application::Cancel(SbEventId id) {
  CancelTimedEvent(id);
}

void Application::HandleFrame(SbPlayer player,
                              const scoped_refptr<VideoFrame>& frame,
                              int z_index,
                              const Rect& rect) {
  AcceptFrame(player, frame, z_index, rect);
}

void Application::SetStartLink(const char* start_link) {
  SB_DCHECK(IsCurrentThread());
  free(start_link_);
  if (start_link) {
    start_link_ = strdup(start_link);
  } else {
    start_link_ = NULL;
  }
}

void Application::DispatchStart(int64_t timestamp) {
  SB_DCHECK(IsCurrentThread());
  SB_DCHECK_EQ(state_, kStateUnstarted);
  DispatchAndDelete(CreateInitialEvent(kSbEventTypeStart, timestamp));
}

void Application::DispatchPreload(int64_t timestamp) {
  SB_DCHECK(IsCurrentThread());
  SB_DCHECK_EQ(state_, kStateUnstarted);
  DispatchAndDelete(CreateInitialEvent(kSbEventTypePreload, timestamp));
}

bool Application::HasPreloadSwitch() {
  return command_line_->HasSwitch(kPreloadSwitch);
}

bool Application::DispatchAndDelete(Application::Event* event) {
  SB_DCHECK(IsCurrentThread());
  if (!event) {
    return true;
  }

  // Ensure the event is deleted unless it is released.
  std::unique_ptr<Event> scoped_event(event);

  // Ensure that we go through the the appropriate lifecycle events based on
  // the current state. If intermediate events need to be processed, use
  // HandleEventAndUpdateState() rather than Inject() for the intermediate
  // events because there may already be other lifecycle events in the queue.

  int64_t timestamp = scoped_event->event->timestamp;
  if (const std::optional<app_lifecycle::Event> lifecycle_event =
          ToLifecycleEvent(scoped_event->event->type);
      lifecycle_event.has_value() &&
      UseVerifiedAppLifecycle(command_line_.get())) {
    const app_lifecycle::TransitionPlan plan =
        app_lifecycle::LookupPlan(ToLifecycleState(state()), *lifecycle_event);
    if (plan.stop_unstarted) {
      state_ = kStateStopped;
      error_level_ = scoped_event->error_level;
      return false;
    }
    for (size_t i = 0; i < plan.synthesized_count; ++i) {
      HandleEventAndUpdateState(
          new Event(static_cast<SbEventType>(plan.synthesized[i]), timestamp,
                    nullptr, nullptr));
    }
    if (!plan.deliver_original) {
      return true;
    }
    if (scoped_event->event->type == kSbEventTypeStop) {
      error_level_ = scoped_event->error_level;
    }
    return HandleEventAndUpdateState(scoped_event.release());
  }

  switch (scoped_event->event->type) {
    case kSbEventTypePreload:
      if (state() != kStateUnstarted) {
        return true;
      }
      break;
    case kSbEventTypeStart:
      if (state() != kStateUnstarted) {
        return DispatchAndDelete(
            new Event(kSbEventTypeFocus, timestamp, NULL, NULL));
      }
      break;
    case kSbEventTypeBlur:
      if (state() != kStateStarted) {
        return true;
      }
      break;
    case kSbEventTypeFocus:
      switch (state()) {
        case kStateStopped:
          return true;
        case kStateFrozen:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeUnfreeze, timestamp, NULL, NULL));
          [[fallthrough]];
        case kStateConcealed:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeReveal, timestamp, NULL, NULL));
          HandleEventAndUpdateState(scoped_event.release());
          return true;
        case kStateBlurred:
          break;
        case kStateStarted:
        case kStateUnstarted:
          return true;
      }
      break;
    case kSbEventTypeConceal:
      switch (state()) {
        case kStateUnstarted:
          return true;
        case kStateStarted:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeBlur, timestamp, NULL, NULL));
          HandleEventAndUpdateState(scoped_event.release());
          return true;
        case kStateBlurred:
          break;
        case kStateConcealed:
        case kStateFrozen:
        case kStateStopped:
          return true;
      }
      break;
    case kSbEventTypeReveal:
      switch (state()) {
        case kStateStopped:
          return true;
        case kStateFrozen:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeUnfreeze, timestamp, NULL, NULL));
          HandleEventAndUpdateState(scoped_event.release());
          return true;
        case kStateConcealed:
          break;
        case kStateBlurred:
        case kStateStarted:
        case kStateUnstarted:
          return true;
      }
      break;
    case kSbEventTypeFreeze:
      switch (state()) {
        case kStateUnstarted:
          return true;
        case kStateStarted:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeBlur, timestamp, NULL, NULL));
          [[fallthrough]];
        case kStateBlurred:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeConceal, timestamp, NULL, NULL));
          HandleEventAndUpdateState(scoped_event.release());
          return true;
        case kStateConcealed:
          break;
        case kStateFrozen:
        case kStateStopped:
          return true;
      }
      break;
    case kSbEventTypeUnfreeze:
      switch (state()) {
        case kStateStopped:
          return true;
        case kStateFrozen:
          break;
        case kStateConcealed:
        case kStateBlurred:
        case kStateStarted:
        case kStateUnstarted:
          return true;
      }
      break;
    case kSbEventTypeStop:
      switch (state()) {
        case kStateUnstarted:
          // Nothing has started, so there's nothing to tear down. Exit the
          // loop, so a platform that defers Start doesn't run forever.
          state_ = kStateStopped;
          error_level_ = scoped_event->error_level;
          return false;
        case kStateStarted:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeBlur, timestamp, NULL, NULL));
          [[fallthrough]];
        case kStateBlurred:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeConceal, timestamp, NULL, NULL));
          [[fallthrough]];
        case kStateConcealed:
          HandleEventAndUpdateState(
              new Event(kSbEventTypeFreeze, timestamp, NULL, NULL));
          break;
        case kStateFrozen:
          break;
        case kStateStopped:
          return true;
      }
      error_level_ = scoped_event->error_level;
      break;
    case kSbEventTypeScheduled: {
      TimedEvent* timed_event =
          reinterpret_cast<TimedEvent*>(scoped_event->event->data);
      timed_event->callback(timed_event->context);
      return true;
    }
    default:
      // A platform that defers Start can get other events first. Don't pass
      // them to the app before it starts, but keep a deep link for Start.
      if (state() == kStateUnstarted) {
        if (scoped_event->event->type == kSbEventTypeLink) {
          SetStartLink(static_cast<const char*>(scoped_event->event->data));
        }
        return true;
      }
      break;
  }

  return HandleEventAndUpdateState(scoped_event.release());
}

bool Application::HandleEventAndUpdateState(Application::Event* event) {
  // Ensure the event is deleted unless it is released.
  std::unique_ptr<Event> scoped_event(event);

  // Call OnSuspend() and OnResume() before the event as needed.
  if (scoped_event->event->type == kSbEventTypeUnfreeze &&
      state() == kStateFrozen) {
    OnResume();
  } else if (scoped_event->event->type == kSbEventTypeFreeze &&
             state() == kStateConcealed) {
    OnSuspend();
  }

  sb_event_handle_callback_(scoped_event->event);

  if (const std::optional<app_lifecycle::Event> lifecycle_event =
          ToLifecycleEvent(scoped_event->event->type);
      lifecycle_event.has_value() &&
      UseVerifiedAppLifecycle(command_line_.get())) {
    const std::optional<app_lifecycle::State> next_state =
        app_lifecycle::LookupNextState(ToLifecycleState(state()),
                                       *lifecycle_event);
    SB_DCHECK(next_state.has_value());
    if (next_state.has_value()) {
      state_ = static_cast<State>(*next_state);
    }
    if (scoped_event->event->type == kSbEventTypeFreeze) {
      active_freeze_epoch_ = scoped_event->wake_or_stop_epoch;
      // Run ~Event() (including any EventHandledCallback such as FreezeDone)
      // while active_freeze_epoch_ identifies this Freeze transition, then
      // clear it immediately so non-transitioning or later events cannot
      // observe it.
      scoped_event.reset();
      active_freeze_epoch_.reset();
    } else if (scoped_event->event->type == kSbEventTypeStop) {
      return false;
    }
    // Should not be unstarted after the first event.
    SB_DCHECK_NE(state(), kStateUnstarted);
    return true;
  }

  switch (scoped_event->event->type) {
    case kSbEventTypePreload:
      SB_DCHECK_EQ(state(), kStateUnstarted);
      state_ = kStateConcealed;
      break;
    case kSbEventTypeStart:
      SB_DCHECK_EQ(state(), kStateUnstarted);
      state_ = kStateStarted;
      break;
    case kSbEventTypeBlur:
      SB_DCHECK_EQ(state(), kStateStarted);
      state_ = kStateBlurred;
      break;
    case kSbEventTypeFocus:
      SB_DCHECK_EQ(state(), kStateBlurred);
      state_ = kStateStarted;
      break;
    case kSbEventTypeConceal:
      SB_DCHECK_EQ(state(), kStateBlurred);
      state_ = kStateConcealed;
      break;
    case kSbEventTypeReveal:
      SB_DCHECK_EQ(state(), kStateConcealed);
      state_ = kStateBlurred;
      break;
    case kSbEventTypeFreeze:
      SB_DCHECK_EQ(state(), kStateConcealed);
      state_ = kStateFrozen;
      active_freeze_epoch_ = scoped_event->wake_or_stop_epoch;
      // Run ~Event() (including any EventHandledCallback such as FreezeDone)
      // while active_freeze_epoch_ identifies this Freeze transition, then
      // clear it immediately so non-transitioning or later events cannot
      // observe it.
      scoped_event.reset();
      active_freeze_epoch_.reset();
      break;
    case kSbEventTypeUnfreeze:
      SB_DCHECK_EQ(state(), kStateFrozen);
      state_ = kStateConcealed;
      break;
    case kSbEventTypeStop:
      SB_DCHECK_EQ(state(), kStateFrozen);
      state_ = kStateStopped;
      return false;
    default:
      break;
  }
  // Should not be unstarted after the first event.
  SB_DCHECK_NE(state(), kStateUnstarted);
  return true;
}

void Application::CallTeardownCallbacks() {
  std::lock_guard lock(callbacks_lock_);
  for (size_t i = 0; i < teardown_callbacks_.size(); ++i) {
    teardown_callbacks_[i]();
  }
}

Application::Event* Application::CreateInitialEvent(SbEventType type,
                                                    int64_t timestamp) {
  SB_DCHECK(type == kSbEventTypePreload || type == kSbEventTypeStart);
  SbEventStartData* start_data = new SbEventStartData();
  memset(start_data, 0, sizeof(SbEventStartData));
  const CommandLine::StringVector& args = command_line_->argv();
  start_data->argument_count = static_cast<int>(args.size());
  // Cobalt web_platform_tests expect an extra argv[argc] set to NULL.
  start_data->argument_values = new char*[start_data->argument_count + 1];
  start_data->argument_values[start_data->argument_count] = NULL;
  for (int i = 0; i < start_data->argument_count; i++) {
    start_data->argument_values[i] = const_cast<char*>(args[i].c_str());
  }
  start_data->link = start_link_;

  return new Event(type, timestamp, start_data, &DeleteStartData);
}

int Application::RunLoop() {
  SB_DCHECK(command_line_);
  if (UseVerifiedAppLifecycle(command_line_.get())) {
    SB_LOG(INFO) << "Using Lean-verified application lifecycle tables (--"
                 << kUseVerifiedAppLifecycleSwitch << ").";
  }
  if (IsPreloadImmediate()) {
    DispatchPreload(CurrentMonotonicTime());
  } else if (IsStartImmediate()) {
    DispatchStart(CurrentMonotonicTime());
  }

  for (;;) {
    if (!DispatchNextEvent()) {
      break;
    }
  }

  CallTeardownCallbacks();
  Teardown();
  return error_level_;
}

}  // namespace starboard
