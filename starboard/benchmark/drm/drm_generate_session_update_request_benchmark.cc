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

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "starboard/benchmark/drm/drm_benchmark_helper.h"
#include "starboard/drm.h"
#include "starboard/shared/starboard/drm/drm_test_helpers.h"
#include "third_party/google_benchmark/src/include/benchmark/benchmark.h"

namespace starboard {
namespace {

// Long enough for a slow TEE, short enough that a missing callback fails the
// run instead of hanging it.
constexpr auto kCallbackTimeout = std::chrono::seconds(5);

// The ticket of the session update request. It only has to differ from the
// server certificate update's kInitialTicket.
constexpr int kSessionTicket = kInitialTicket + 1;

// The results of the SbDrmGenerateSessionUpdateRequest() and
// SbDrmUpdateServerCertificate() callbacks of one DRM system, which may run
// before those calls return or later on another thread.
//
// Lifetime and ownership: Owned by the benchmark for one iteration. Passed as
// the context of the DRM system, so it must outlive that system.
//
// Threading model: The callbacks can run on any thread; the benchmark waits on
// its own thread.
class DrmCallbackWaiter {
 public:
  // The arguments of the session update request callback, and when it ran.
  struct SessionUpdateRequest {
    std::chrono::steady_clock::time_point time;
    SbDrmStatus status;
    SbDrmSessionRequestType type;
    std::string session_id;
  };

  // Returns std::nullopt if the callback doesn't run within |timeout|.
  std::optional<SessionUpdateRequest> WaitForSessionUpdateRequest(
      std::chrono::steady_clock::duration timeout) {
    std::unique_lock lock(mutex_);
    condition_.wait_for(lock, timeout,
                        [this] { return session_update_request_.has_value(); });
    return session_update_request_;
  }

  // Returns std::nullopt if the callback doesn't run within |timeout|.
  std::optional<SbDrmStatus> WaitForServerCertificateUpdated(
      std::chrono::steady_clock::duration timeout) {
    std::unique_lock lock(mutex_);
    condition_.wait_for(lock, timeout, [this] {
      return server_certificate_status_.has_value();
    });
    return server_certificate_status_;
  }

  static void OnSessionUpdateRequest(SbDrmSystem drm_system,
                                     void* context,
                                     int ticket,
                                     SbDrmStatus status,
                                     SbDrmSessionRequestType type,
                                     const char* error_message,
                                     const void* session_id,
                                     int session_id_size,
                                     const void* content,
                                     int content_size,
                                     const char* url) {
    const auto now = std::chrono::steady_clock::now();
    if (ticket != kSessionTicket) {
      // Not the response to the request being timed.
      return;
    }
    auto* waiter = static_cast<DrmCallbackWaiter*>(context);
    std::lock_guard lock(waiter->mutex_);
    if (waiter->session_update_request_) {
      return;
    }
    SessionUpdateRequest& request = waiter->session_update_request_.emplace();
    request.time = now;
    request.status = status;
    request.type = type;
    if (session_id) {
      request.session_id.assign(static_cast<const char*>(session_id),
                                session_id_size);
    }
    waiter->condition_.notify_all();
  }

  static void OnServerCertificateUpdated(SbDrmSystem drm_system,
                                         void* context,
                                         int ticket,
                                         SbDrmStatus status,
                                         const char* error_message) {
    auto* waiter = static_cast<DrmCallbackWaiter*>(context);
    std::lock_guard lock(waiter->mutex_);
    waiter->server_certificate_status_ = status;
    waiter->condition_.notify_all();
  }

 private:
  // Guards |session_update_request_| and |server_certificate_status_|, which
  // the callbacks set and the Wait*() methods read. |condition_| is signaled
  // whenever either is set.
  std::mutex mutex_;
  std::condition_variable condition_;
  std::optional<SessionUpdateRequest> session_update_request_;
  std::optional<SbDrmStatus> server_certificate_status_;
};

// Measures SbDrmGenerateSessionUpdateRequest() for the first session on a new
// DRM system, as every encrypted playback does, from the call until its
// session update request callback runs. The time the call itself takes is
// reported in the call_us counter. The DRM system is created, given the
// Widevine server certificate if it supports one, and destroyed outside the
// timer.
//
// The init data is the Widevine CENC init data the NPLB DRM tests use, so only
// Widevine key systems are measured. A device that isn't provisioned asks for
// provisioning instead of a license, and is skipped.
void BM_DrmGenerateSessionUpdateRequest(::benchmark::State& state,
                                        const char* key_system) {
  if (std::string_view(key_system).find("widevine") == std::string_view::npos) {
    state.SkipWithMessage("The init data is Widevine-only");
    return;
  }
  // Untimed; also warms up (see IsDrmKeySystemSupported()).
  if (!IsDrmKeySystemSupported(key_system)) {
    state.SkipWithMessage("Key system is not supported");
    return;
  }

  double total_call_us = 0;
  for (auto _ : state) {
    // Not timed.
    DrmCallbackWaiter waiter;
    SbDrmSystem drm_system = SbDrmCreateSystem(
        key_system, &waiter, DrmCallbackWaiter::OnSessionUpdateRequest,
        DummySessionUpdatedFunc, DummySessionKeyStatusesChangedFunc,
        DrmCallbackWaiter::OnServerCertificateUpdated, DummySessionClosedFunc);
    if (!SbDrmSystemIsValid(drm_system)) {
      state.SkipWithError("SbDrmCreateSystem failed");
      break;
    }
    if (SbDrmIsServerCertificateUpdatable(drm_system)) {
      SbDrmUpdateServerCertificate(drm_system, kInitialTicket,
                                   kWidevineCertificate,
                                   sizeof(kWidevineCertificate));
      if (waiter.WaitForServerCertificateUpdated(kCallbackTimeout) !=
          kSbDrmStatusSuccess) {
        SbDrmDestroySystem(drm_system);
        state.SkipWithError("SbDrmUpdateServerCertificate failed");
        break;
      }
    }

    auto start_time = std::chrono::steady_clock::now();
    SbDrmGenerateSessionUpdateRequest(drm_system, kSessionTicket,
                                      kCencInitDataType, kCencInitData,
                                      sizeof(kCencInitData));
    auto call_end_time = std::chrono::steady_clock::now();
    std::optional<DrmCallbackWaiter::SessionUpdateRequest> request =
        waiter.WaitForSessionUpdateRequest(kCallbackTimeout);

    // Not timed.
    const bool got_license_request =
        request && request->status == kSbDrmStatusSuccess &&
        request->type == kSbDrmSessionRequestTypeLicenseRequest;
    if (got_license_request) {
      SbDrmCloseSession(drm_system, request->session_id.data(),
                        request->session_id.size());
    }
    SbDrmDestroySystem(drm_system);

    if (!request) {
      state.SkipWithError("Timed out waiting for the session update request");
      break;
    }
    if (request->status != kSbDrmStatusSuccess) {
      state.SkipWithError("SbDrmGenerateSessionUpdateRequest failed");
      break;
    }
    if (!got_license_request) {
      state.SkipWithMessage("The device asked for provisioning, not a license");
      break;
    }

    std::chrono::duration<double> elapsed = request->time - start_time;
    state.SetIterationTime(elapsed.count());
    total_call_us +=
        std::chrono::duration<double, std::micro>(call_end_time - start_time)
            .count();
  }
  state.counters["call_us"] =
      ::benchmark::Counter(total_call_us, ::benchmark::Counter::kAvgIterations);
}

// Explicit iteration counts bound total runtime and provide a uniform 20-sample
// run across platforms, since every iteration also creates and destroys a DRM
// system outside the timer.
[[maybe_unused]] const bool kRegistered =
    RegisterDrmBenchmarks("BM_DrmGenerateSessionUpdateRequest",
                          BM_DrmGenerateSessionUpdateRequest,
                          [](::benchmark::internal::Benchmark* benchmark) {
                            benchmark->UseManualTime()
                                ->Unit(::benchmark::kMicrosecond)
                                ->Iterations(20);
                          });

}  // namespace
}  // namespace starboard
