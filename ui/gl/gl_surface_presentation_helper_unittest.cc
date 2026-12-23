// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/gl/gl_surface_presentation_helper.h"

#include "build/build_config.h"

#if BUILDFLAG(IS_COBALT) && !BUILDFLAG(IS_ANDROID)

#include <algorithm>
#include <atomic>
#include <memory>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/test_mock_time_task_runner.h"
#include "base/threading/platform_thread.h"
#include "base/time/time.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/presentation_feedback.h"
#include "ui/gl/cobalt_buffered_presentation_pacer.h"
#include "ui/gl/gl_context_stub.h"
#include "ui/gl/gl_display.h"
#include "ui/gl/gl_egl_api_implementation.h"
#include "ui/gl/gl_features.h"
#include "ui/gl/gl_mock.h"
#include "ui/gl/gl_surface_egl.h"
#include "ui/gl/gl_surface_stub.h"
#include "ui/gl/gpu_timing.h"
#include "ui/gl/gpu_timing_fake.h"
#include "ui/gl/test/gl_surface_test_support.h"

namespace gl {
namespace {

using ::testing::_;
using ::testing::DoAll;
using ::testing::Invoke;
using ::testing::NotNull;
using ::testing::Return;
using ::testing::SetArgPointee;

// GLContextStub subclass exposing a test GLDisplayEGL (and optional null
// GPUTimingClient simulation) so GLFence::IsSupported() and EGL sync creation
// follow the EGL path under test.
//
// Lifetime and ownership: Ref-counted via GLContext; owned by the test fixture
// and dropped in TearDown() before GLDisplayEGL shutdown.
// Threading model: Single-threaded; used exclusively on the test's main/GPU
// task runner.
class TestGLContextWithEGLDisplay : public GLContextStub {
 public:
  explicit TestGLContextWithEGLDisplay(GLDisplayEGL* display_egl)
      : display_egl_(display_egl) {}

  void set_return_null_gpu_timing_client(bool value) {
    return_null_gpu_timing_client_ = value;
  }

  void set_fail_make_current(bool value) { fail_make_current_ = value; }

  int make_current_calls() const { return make_current_calls_; }

  bool MakeCurrentImpl(GLSurface* surface) override {
    ++make_current_calls_;
    if (fail_make_current_) {
      return false;
    }
    return GLContextStub::MakeCurrentImpl(surface);
  }

  GLDisplayEGL* GetGLDisplayEGL() override { return display_egl_; }
  scoped_refptr<GPUTimingClient> CreateGPUTimingClient() override {
    if (return_null_gpu_timing_client_) {
      return nullptr;
    }
    return GLContextStub::CreateGPUTimingClient();
  }

 private:
  ~TestGLContextWithEGLDisplay() override = default;
  raw_ptr<GLDisplayEGL> display_egl_;
  bool return_null_gpu_timing_client_ = false;
  bool fail_make_current_ = false;
  int make_current_calls_ = 0;
};

// Test fixture wiring mock GL/EGL bindings and a single-threaded task
// environment to exercise GLSurfacePresentationHelper fallback paths.
//
// Lifetime and ownership: Instantiated per GoogleTest case; owns
// MockGLInterface and RealEGLApi for the duration of SetUp()..TearDown().
// Threading model: Fixture setup/teardown and helper calls run on the test
// main thread; static fake EGL sync callbacks use atomics so worker-thread
// eglClientWaitSyncKHR calls are thread-safe.
class GLSurfacePresentationHelperTest : public testing::Test {
 public:
  void SetUp() override {
    ResetFakeEGLState();

    SetGLGetProcAddressProc(MockGLInterface::GetGLProcAddress);
    display_ = GLSurfaceTestSupport::InitializeOneOffWithMockBindings();
    gl_ = std::make_unique<::testing::NiceMock<MockGLInterface>>();
    MockGLInterface::SetGLInterface(gl_.get());

    egl_api_ = std::make_unique<RealEGLApi>();
    egl_api_->Initialize(&g_driver_egl);
    g_current_egl_context = egl_api_.get();
    g_driver_egl.fn.eglGetCurrentDisplayFn = &FakeGetCurrentDisplay;
    g_driver_egl.fn.eglCreateSyncKHRFn = &FakeCreateSyncKHR;
    g_driver_egl.fn.eglClientWaitSyncKHRFn = &FakeClientWaitSyncKHR;
    g_driver_egl.fn.eglDestroySyncKHRFn = &FakeDestroySyncKHR;
    g_driver_egl.fn.eglGetSyncAttribKHRFn = &FakeGetSyncAttribKHR;
    g_driver_egl.fn.eglGetErrorFn = &FakeGetError;

    display_egl_ = display_->GetAs<GLDisplayEGL>();
    ASSERT_NE(nullptr, display_egl_);
    display_egl_->SetDisplay(FakeGetCurrentDisplay());
    display_egl_->ext->b_EGL_KHR_fence_sync = true;
    display_egl_->ext->b_EGL_KHR_wait_sync = true;
    display_egl_->ext->b_EGL_ANGLE_global_fence_sync = false;

    context_ = base::MakeRefCounted<TestGLContextWithEGLDisplay>(display_egl_);
    context_->SetExtensionsString("GL_EXT_disjoint_timer_query");
    context_->SetGLVersionString("OpenGL ES 3.0");
    surface_ = base::MakeRefCounted<GLSurfaceStub>();
    ASSERT_TRUE(context_->MakeCurrent(surface_.get()));
    gpu_timing_fake_.Reset();
  }

  void TearDown() override {
    context_ = nullptr;
    surface_ = nullptr;
    display_egl_ = nullptr;
    g_current_egl_context = nullptr;
    egl_api_.reset();
    g_driver_egl.ClearBindings();
    MockGLInterface::SetGLInterface(nullptr);
    GLSurfaceTestSupport::ShutdownGL(display_);
    display_ = nullptr;
    gl_.reset();
    ResetFakeEGLState();
  }

 protected:
  static void ResetFakeEGLState() {
    next_sync_id_.store(1, std::memory_order_relaxed);
    created_syncs_.store(0, std::memory_order_relaxed);
    destroyed_syncs_.store(0, std::memory_order_relaxed);
    wait_calls_.store(0, std::memory_order_relaxed);
    block_fence_signal_.store(false, std::memory_order_relaxed);
    fail_client_wait_.store(false, std::memory_order_relaxed);
    fence_signal_delay_ms_.store(0, std::memory_order_relaxed);
    last_fence_signaled_ticks_us_.store(0, std::memory_order_relaxed);
    fence_signaled_event_ = nullptr;
  }

  static EGLDisplay GL_BINDING_CALL FakeGetCurrentDisplay() {
    return reinterpret_cast<EGLDisplay>(0x1);
  }

  static EGLSyncKHR GL_BINDING_CALL FakeCreateSyncKHR(EGLDisplay,
                                                      EGLenum,
                                                      const EGLint*) {
    created_syncs_.fetch_add(1, std::memory_order_relaxed);
    const uintptr_t id = next_sync_id_.fetch_add(1, std::memory_order_relaxed);
    return reinterpret_cast<EGLSyncKHR>(id);
  }

  static EGLint GL_BINDING_CALL FakeClientWaitSyncKHR(EGLDisplay,
                                                      EGLSyncKHR,
                                                      EGLint,
                                                      EGLTimeKHR timeout_ns) {
    wait_calls_.fetch_add(1, std::memory_order_relaxed);
    if (fail_client_wait_.load(std::memory_order_acquire)) {
      return EGL_FALSE;
    }
    if (block_fence_signal_.load(std::memory_order_acquire)) {
      base::PlatformThread::Sleep(base::Nanoseconds(
          std::min<EGLTimeKHR>(timeout_ns, 1'000'000 /* 1ms */)));
      return EGL_TIMEOUT_EXPIRED_KHR;
    }
    const int delay_ms = fence_signal_delay_ms_.load(std::memory_order_relaxed);
    if (delay_ms > 0) {
      base::PlatformThread::Sleep(base::Milliseconds(delay_ms));
    }
    const int64_t signaled_us =
        (base::TimeTicks::Now() - base::TimeTicks()).InMicroseconds();
    last_fence_signaled_ticks_us_.store(signaled_us, std::memory_order_release);
    if (base::WaitableEvent* event =
            fence_signaled_event_.load(std::memory_order_acquire)) {
      event->Signal();
    }
    return EGL_CONDITION_SATISFIED_KHR;
  }

  static EGLBoolean GL_BINDING_CALL FakeDestroySyncKHR(EGLDisplay, EGLSyncKHR) {
    destroyed_syncs_.fetch_add(1, std::memory_order_relaxed);
    return EGL_TRUE;
  }

  static EGLBoolean GL_BINDING_CALL FakeGetSyncAttribKHR(EGLDisplay,
                                                         EGLSyncKHR,
                                                         EGLint,
                                                         EGLint* value) {
    *value = EGL_SIGNALED_KHR;
    return EGL_TRUE;
  }

  static EGLint GL_BINDING_CALL FakeGetError() { return EGL_SUCCESS; }

  std::unique_ptr<::testing::NiceMock<MockGLInterface>> gl_;
  std::unique_ptr<RealEGLApi> egl_api_;
  raw_ptr<GLDisplay> display_ = nullptr;
  raw_ptr<GLDisplayEGL> display_egl_ = nullptr;
  scoped_refptr<TestGLContextWithEGLDisplay> context_;
  scoped_refptr<GLSurfaceStub> surface_;
  GPUTimingFake gpu_timing_fake_;

  static std::atomic<uintptr_t> next_sync_id_;
  static std::atomic<int> created_syncs_;
  static std::atomic<int> destroyed_syncs_;
  static std::atomic<int> wait_calls_;
  static std::atomic<bool> block_fence_signal_;
  static std::atomic<bool> fail_client_wait_;
  static std::atomic<int> fence_signal_delay_ms_;
  static std::atomic<int64_t> last_fence_signaled_ticks_us_;
  static std::atomic<base::WaitableEvent*> fence_signaled_event_;
};

std::atomic<uintptr_t> GLSurfacePresentationHelperTest::next_sync_id_{1};
std::atomic<int> GLSurfacePresentationHelperTest::created_syncs_{0};
std::atomic<int> GLSurfacePresentationHelperTest::destroyed_syncs_{0};
std::atomic<int> GLSurfacePresentationHelperTest::wait_calls_{0};
std::atomic<bool> GLSurfacePresentationHelperTest::block_fence_signal_{false};
std::atomic<bool> GLSurfacePresentationHelperTest::fail_client_wait_{false};
std::atomic<int> GLSurfacePresentationHelperTest::fence_signal_delay_ms_{0};
std::atomic<int64_t>
    GLSurfacePresentationHelperTest::last_fence_signaled_ticks_us_{0};
std::atomic<base::WaitableEvent*>
    GLSurfacePresentationHelperTest::fence_signaled_event_{nullptr};

// When video playback or UI rendering runs on GPU drivers that truncate
// GL_TIMESTAMP_EXT query results to float32 at high uptime (e.g. Mali after
// 68.7s), GLSurfacePresentationHelper switches from GPUTimer to GLFence after 6
// frames without failing presentation or causing playback stutter.
TEST_F(GLSurfacePresentationHelperTest,
       FallsBackFromFloat32QuantizedGPUTimerToSubMsAsyncEGLFence) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));

  int query_counter_calls = 0;
  int64_t current_ns = 31LL * 3600 * base::Time::kNanosecondsPerSecond + 9999;
  uint64_t truncated_query_ns = 0;
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .WillRepeatedly(Invoke([&](GLuint, GLenum) {
        ++query_counter_calls;
        truncated_query_ns =
            static_cast<uint64_t>(static_cast<float>(current_ns));
      }));
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(
          Invoke([&](GLenum, GLint64* data) { *data = current_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = truncated_query_ns;
      }));

  // Bind GPUTiming's fake CPU clock so simulated 31h timestamps match CPU time.
  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // First 6 frames run on GPUTimer until float32 quantization is confirmed.
  for (int i = 0; i < 6; ++i) {
    gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
    base::RunLoop loop;
    gfx::PresentationFeedback received;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            received = fb;
            loop.Quit();
          }));
    }
    current_ns += 8'000'000;
    gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
    loop.Run();
    EXPECT_FALSE(received.failed());
  }
  EXPECT_EQ(6, query_counter_calls);
  EXPECT_EQ(0, created_syncs_.load());

  // Frame 7 must fall back to off-thread GLFenceEGL waiting and stamp the
  // timestamp when the worker wakes up (not when the GPU thread later runs).
  base::WaitableEvent signaled_event;
  fence_signaled_event_.store(&signaled_event, std::memory_order_release);
  fence_signal_delay_ms_.store(2, std::memory_order_relaxed);
  base::RunLoop fence_loop;
  gfx::PresentationFeedback fence_feedback;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fence_feedback = fb;
          fence_loop.Quit();
        }));
    // Worker wait must not start during PreSwapBuffers before eglSwapBuffers
    // and PostSwapBuffers complete.
    EXPECT_EQ(0, wait_calls_.load());
  }
  signaled_event.Wait();
  // Yield briefly so WaitOnWorker records completion_ticks_us_, then block
  // the GPU thread for 20ms so any main-thread Now() poll would be >=20ms
  // later than the worker's completion timestamp.
  base::PlatformThread::Sleep(base::Milliseconds(20));
  const base::TimeTicks after_gpu_sleep = base::TimeTicks::Now();
  fence_signaled_event_.store(nullptr, std::memory_order_release);
  fence_loop.Run();

  EXPECT_EQ(6, query_counter_calls);
  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_GE(wait_calls_.load(), 1);
  EXPECT_EQ(1, destroyed_syncs_.load());
  EXPECT_FALSE(fence_feedback.failed());

  const base::TimeTicks expected_signal_time =
      base::TimeTicks() + base::Microseconds(last_fence_signaled_ticks_us_.load(
                              std::memory_order_acquire));
  EXPECT_GE(fence_feedback.timestamp, expected_signal_time);
  EXPECT_LT(fence_feedback.timestamp, after_gpu_sleep - base::Milliseconds(10));
}

// When starting video playback or UI rendering on platforms with unpatched Mali
// GPU drivers where glGetInteger64v(GL_TIMESTAMP_EXT) and query results have
// mismatched timebases (~7113s skew), GLSurfacePresentationHelper discards the
// skewed timestamps in favor of TimeTicks::Now() and falls back to GLFence
// after 2 frames so playback telemetry does not record multi-hour frame
// intervals.
TEST_F(GLSurfacePresentationHelperTest,
       FallsBackFromCalibrationMismatchedGPUTimerToGLFence) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));

  // Simulate unpatched Mali where glGetInteger64v(GL_TIMESTAMP_EXT) returns raw
  // 24 MHz crystal ticks while GL_QUERY_RESULT is in nanoseconds (~7113s skew).
  int query_counter_calls = 0;
  int64_t current_ns = 3600LL * base::Time::kNanosecondsPerSecond + 777;
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .WillRepeatedly(Invoke([&](GLuint, GLenum) { ++query_counter_calls; }));
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke(
          [&](GLenum, GLint64* data) { *data = (current_ns * 24) / 1000; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(current_ns);
      }));

  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // First 2 frames detect calibration mismatch and must discard the skewed
  // ~7113s GPU timestamp in favor of TimeTicks::Now().
  for (int i = 0; i < 2; ++i) {
    gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
    const base::TimeTicks before = base::TimeTicks::Now();
    base::RunLoop loop;
    gfx::PresentationFeedback received;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            received = fb;
            loop.Quit();
          }));
    }
    current_ns += 16'667'000;
    gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
    loop.Run();
    const base::TimeTicks after = base::TimeTicks::Now();
    EXPECT_FALSE(received.failed());
    EXPECT_GE(received.timestamp, before);
    EXPECT_LE(received.timestamp, after);
  }
  EXPECT_EQ(2, query_counter_calls);
  EXPECT_EQ(0, created_syncs_.load());

  // Frame 3 must permanently switch to GLFence.
  base::RunLoop fence_loop;
  gfx::PresentationFeedback fence_feedback;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fence_feedback = fb;
          fence_loop.Quit();
        }));
  }
  fence_loop.Run();

  EXPECT_EQ(2, query_counter_calls);
  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_GE(wait_calls_.load(), 1);
  EXPECT_EQ(1, destroyed_syncs_.load());
  EXPECT_FALSE(fence_feedback.failed());
}

// Verifies that when UI/video rendering pipelines multiple swaps before
// CheckPendingFrames() runs on a driver with uncalibrated GL_TIMESTAMP_EXT
// units, skewed multi-hour GPU timestamps are discarded for every queued frame
// so presentation/FPS telemetry does not see a bogus interval spike on the
// second frame.
TEST_F(GLSurfacePresentationHelperTest,
       DiscardsSkewedTimestampsAcrossMultipleQueuedFrames) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));

  int query_counter_calls = 0;
  int64_t current_ns = 3600LL * base::Time::kNanosecondsPerSecond + 777;
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .WillRepeatedly(Invoke([&](GLuint, GLenum) { ++query_counter_calls; }));
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke(
          [&](GLenum, GLint64* data) { *data = (current_ns * 24) / 1000; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(current_ns);
      }));

  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  const base::TimeTicks before = base::TimeTicks::Now();
  base::RunLoop loop;
  gfx::PresentationFeedback fb1;
  gfx::PresentationFeedback fb2;
  int callbacks = 0;
  auto on_present = [&](gfx::PresentationFeedback* out,
                        const gfx::PresentationFeedback& fb) {
    *out = fb;
    if (++callbacks == 2) {
      loop.Quit();
    }
  };
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap1(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          on_present(&fb1, fb);
        }));
  }
  current_ns += 16'667'000;
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap2(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          on_present(&fb2, fb);
        }));
  }
  loop.Run();
  const base::TimeTicks after = base::TimeTicks::Now();

  EXPECT_FALSE(fb1.failed());
  EXPECT_FALSE(fb2.failed());
  EXPECT_EQ(2, query_counter_calls);
  EXPECT_GE(fb1.timestamp, before);
  EXPECT_LE(fb1.timestamp, after);
  EXPECT_GE(fb2.timestamp, before);
  EXPECT_LE(fb2.timestamp, after);
}

// When video playback initializes on contexts where GPU timing is unsupported
// (e.g. stub contexts returning null GPUTimingClient),
// GLSurfacePresentationHelper falls back cleanly to GLFence without crashing.
TEST_F(GLSurfacePresentationHelperTest,
       HandlesNullGPUTimingClientByFallingBackToGLFence) {
  context_->set_return_null_gpu_timing_client(true);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  base::RunLoop fence_loop;
  gfx::PresentationFeedback fence_feedback;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fence_feedback = fb;
          fence_loop.Quit();
        }));
  }
  fence_loop.Run();

  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_GE(wait_calls_.load(), 1);
  EXPECT_EQ(1, destroyed_syncs_.load());
  EXPECT_FALSE(fence_feedback.failed());
}

// Verifies that when the surface/helper is destroyed while an async EGLSyncKHR
// wait is in flight (e.g. during Cobalt suspend/conceal before eglTerminate),
// ~GLSurfacePresentationHelper() synchronously cancels and destroys the
// EGLSyncKHR handle before returning.
TEST_F(GLSurfacePresentationHelperTest,
       CancelsAndDestroysPendingAsyncFenceBeforeDestructorReturns) {
  // Disable GL_TIMESTAMP_EXT so GLSurfacePresentationHelper uses async EGL
  // fences immediately.
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(0), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));

  block_fence_signal_.store(true, std::memory_order_release);
  bool failed_callback_ran = false;
  {
    GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
    helper.OnMakeCurrent(context_.get(), surface_.get());
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            EXPECT_TRUE(fb.failed());
            failed_callback_ran = true;
          }));
    }
    EXPECT_EQ(1, created_syncs_.load());
  }

  // ~GLSurfacePresentationHelper() must synchronously cancel the worker and
  // destroy the EGLSyncKHR before returning (safe against subsequent
  // eglTerminate).
  EXPECT_TRUE(failed_callback_ran);
  EXPECT_EQ(1, destroyed_syncs_.load());
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(1, destroyed_syncs_.load());
}

// Verifies that if eglClientWaitSyncKHR returns EGL_FALSE on the worker thread,
// the helper logs and completes presentation without hitting a fatal NOTREACHED
// crash.
TEST_F(GLSurfacePresentationHelperTest, HandlesClientWaitErrorWithoutCrashing) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(0), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));

  fail_client_wait_.store(true, std::memory_order_release);
  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  const base::TimeTicks before =
      base::TimeTicks() +
      base::Microseconds(
          (base::TimeTicks::Now() - base::TimeTicks()).InMicroseconds());
  base::RunLoop loop;
  gfx::PresentationFeedback received;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          received = fb;
          loop.Quit();
        }));
  }
  loop.Run();
  const base::TimeTicks after = base::TimeTicks::Now();

  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_EQ(1, wait_calls_.load());
  EXPECT_EQ(1, destroyed_syncs_.load());
  EXPECT_FALSE(received.failed());
  EXPECT_GE(received.timestamp, before);
  EXPECT_LE(received.timestamp, after);
}

// Verifies that when eglSwapBuffers fails (SWAP_FAILED), PostSwapBuffers
// immediately cancels and destroys the fence without dispatching a worker wait
// and reports PresentationFeedback::Failure().
TEST_F(GLSurfacePresentationHelperTest, SwapFailedCancelsPendingAsyncFence) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(0), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));

  block_fence_signal_.store(true, std::memory_order_release);
  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  base::RunLoop loop;
  gfx::PresentationFeedback received;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          received = fb;
          loop.Quit();
        }));
    swap.set_result(gfx::SwapResult::SWAP_FAILED);
  }
  loop.Run();

  EXPECT_TRUE(received.failed());
  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_EQ(0, wait_calls_.load());
  EXPECT_EQ(1, destroyed_syncs_.load());
}

// Verifies that completing an async EGLSyncKHR wait does not invoke
// GLContext::MakeCurrent(surface_) on the GPU thread when no GL queries or
// synchronous GLFence objects are pending, preventing async fence completion
// callbacks from mutating GL context bindings or triggering spurious context
// loss between swaps.
TEST_F(GLSurfacePresentationHelperTest,
       AsyncFenceCompletionDoesNotCallMakeCurrentOnGPUThread) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(0), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  const int calls_before_swap = context_->make_current_calls();
  // Even if MakeCurrent would fail (e.g. another surface/context is active or
  // surface is being torn down), purely atomic FenceWaitState completion does
  // not touch GL state and must not call MakeCurrent.
  context_->set_fail_make_current(true);

  base::RunLoop loop;
  gfx::PresentationFeedback received;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          received = fb;
          loop.Quit();
        }));
  }
  loop.Run();

  EXPECT_FALSE(received.failed());
  EXPECT_EQ(calls_before_swap, context_->make_current_calls());
}

// Verifies that when a queued GPUTimer frame triggers CheckAndResetTimerErrors
// while a subsequent FenceWaitState frame is already queued behind it in
// pending_frames_, CheckPendingFrames() drains both the flushed timer frame and
// the completed async fence frame in FIFO order without stranding the fence
// callback.
TEST_F(GLSurfacePresentationHelperTest,
       DrainsMixedTimerErrorAndAsyncFenceQueueWithoutStrandingCallback) {
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));

  int64_t current_ns = 3600LL * base::Time::kNanosecondsPerSecond + 777;
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT)).Times(3);
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke(
          [&](GLenum, GLint64* data) { *data = (current_ns * 24) / 1000; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(current_ns);
      }));

  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // Complete frame 1 so calibration_error_streak_ reaches 1.
  {
    base::RunLoop loop1;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap1(
          &helper,
          base::BindLambdaForTesting(
              [&](const gfx::PresentationFeedback&) { loop1.Quit(); }));
    }
    current_ns += 16'667'000;
    gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
    loop1.Run();
  }

  // Queue frame 2 (still uses GPUTimer since streak == 1 < 2). Before
  // CheckPendingFrames() runs for frame 2, trigger a second calibration-skewed
  // query via timing_setup so AreTimestampQueriesPrecise() flips to false while
  // frame 2's timer is still in pending_frames_. Then queue frame 3, which
  // creates an async FenceWaitState behind frame 2's timer.
  base::RunLoop both_done;
  std::vector<int> completion_order;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap2(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          EXPECT_FALSE(fb.failed());
          completion_order.push_back(2);
          if (completion_order.size() == 2u) {
            both_done.Quit();
          }
        }));
  }

  current_ns += 16'667'000;
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
  std::unique_ptr<GPUTimer> flip_timer = timing_setup->CreateGPUTimer(false);
  flip_timer->QueryTimeStamp();
  ASSERT_TRUE(flip_timer->IsAvailable());
  flip_timer->Destroy(true);
  ASSERT_FALSE(timing_setup->AreTimestampQueriesPrecise());

  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap3(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          EXPECT_FALSE(fb.failed());
          completion_order.push_back(3);
          if (completion_order.size() == 2u) {
            both_done.Quit();
          }
        }));
  }

  both_done.Run();
  ASSERT_EQ(2u, completion_order.size());
  EXPECT_EQ(2, completion_order[0]);
  EXPECT_EQ(3, completion_order[1]);
  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_EQ(1, destroyed_syncs_.load());
}

// Covers the default-OFF production configuration where
// features::kCobaltBufferedSwapPacing is disabled: GLSurfacePresentationHelper
// must not allocate CobaltBufferedPresentationPacer and must leave stock
// presentation feedback behavior completely unchanged.
TEST_F(GLSurfacePresentationHelperTest,
       DefaultOffLeavesBufferedPacerNullAndBehaviorUnchanged) {
  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  EXPECT_EQ(nullptr, helper.buffered_pacer_for_testing());
}

// Covers buffered TV UI animations where two fast 6 ms frames pre-fill the EGL
// surface buffer queue followed by a 24 ms spike and a 50 ms genuine stall:
// pre-buffered frames must defer callback delivery until their FIFO VSync slot
// arrives (without calling MakeCurrent) and preserve writes_done_timestamp,
// while genuine buffer queue underruns report the true >33 ms dropped interval.
TEST_F(
    GLSurfacePresentationHelperTest,
    SpacesPreBufferedFramesOntoMonotonicFIFOVSyncSlotsAndPreservesWritesDone) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));

  int64_t gpu_ns = 1'000'000'000LL;
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint64* data) { *data = gpu_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(gpu_ns);
      }));

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(1));
  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  constexpr base::TimeTicks kOrigin = base::TimeTicks() + base::Seconds(1);
  constexpr base::TimeDelta kVSync = base::Seconds(1) / 60;

  // Frame 1 finishes at t = 1000 ms.
  gfx::PresentationFeedback fb1;
  {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            fb1 = fb;
            loop.Quit();
          }));
    }
    loop.Run();
  }
  EXPECT_EQ(kOrigin, fb1.timestamp);
  EXPECT_EQ(kOrigin, fb1.writes_done_timestamp);
  EXPECT_EQ(kVSync, fb1.interval);

  // Frame 2 finishes rendering into a free back buffer 6 ms later (t = 1006
  // ms), ahead of its FIFO VSync slot at 1016.666 ms. Once the deferred
  // callback runs at next_slot, timestamp must equal fb1.timestamp + kVSync (<=
  // Now) while writes_done_timestamp preserves the 1006 ms GPU completion time.
  gpu_ns += 6'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock(base::Milliseconds(6));
  gfx::PresentationFeedback fb2;
  bool fb2_ran = false;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fb2 = fb;
          fb2_ran = true;
        }));
  }
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(fb2_ran);

  const int make_current_before_deferred = context_->make_current_calls();
  mock_runner->FastForwardBy(kVSync - base::Milliseconds(6));
  ASSERT_TRUE(fb2_ran);
  EXPECT_EQ(fb1.timestamp + kVSync, fb2.timestamp);
  EXPECT_EQ(kOrigin + base::Milliseconds(6), fb2.writes_done_timestamp);
  EXPECT_EQ(0, context_->make_current_calls() - make_current_before_deferred);

  // Frame 3 spikes to 24 ms from 1006 ms -> 1030 ms (still beating its FIFO
  // VSync slot at fb2.timestamp + kVSync = 1033.332 ms).
  gpu_ns += 24'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock((kOrigin + base::Milliseconds(34)) -
                                    mock_runner->NowTicks());
  gfx::PresentationFeedback fb3;
  {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            fb3 = fb;
            loop.Quit();
          }));
    }
    loop.Run();
  }
  EXPECT_EQ(fb2.timestamp + kVSync, fb3.timestamp);
  EXPECT_EQ(kOrigin + base::Milliseconds(30), fb3.writes_done_timestamp);

  // Frame 4 stalls for 50 ms (1030 -> 1080 ms, missing the 1050 ms VSync slot):
  // must report the real underrun timestamp rather than masking the drop.
  gpu_ns += 50'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock((kOrigin + base::Milliseconds(80)) -
                                    mock_runner->NowTicks());
  gfx::PresentationFeedback fb4;
  {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            fb4 = fb;
            loop.Quit();
          }));
    }
    loop.Run();
  }
  EXPECT_EQ(kOrigin + base::Milliseconds(80), fb4.timestamp);
  EXPECT_GT(fb4.timestamp - fb3.timestamp, base::Milliseconds(40));
}

// Covers 50 Hz PAL/European TV displays without a VSyncProvider: verifies both
// runtime calibration from 16 consistent 20 ms full-queue PostSwapBuffers
// intervals and immediate override when an authoritative display interval is
// supplied.
TEST_F(
    GLSurfacePresentationHelperTest,
    Calibrates50HzNominalIntervalFromBlockingSwapCadenceAndAuthoritativeOverride) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  context_->set_return_null_gpu_timing_client(true);

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(10));

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  gfx::PresentationFeedback last_fb;
  for (int i = 0; i < 9; ++i) {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            last_fb = fb;
            loop.Quit();
          }));
      if (i > 0) {
        mock_runner->AdvanceMockTickClock(base::Milliseconds(20));
      }
    }
    loop.Run();
  }
  EXPECT_EQ(base::Milliseconds(20), last_fb.interval);

  // An authoritative interval takes precedence immediately without waiting for
  // swap-cadence calibration.
  helper.SetNominalVSyncIntervalForTesting(base::Seconds(1) / 60);
  {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            last_fb = fb;
            loop.Quit();
          }));
    }
    loop.Run();
  }
  EXPECT_EQ(base::Seconds(1) / 60, last_fb.interval);
}

// Covers the fallback CheckPendingFrames() branch when GPU timer disjoint
// occurs (or on Android drivers where EGL timestamps, GPU timers, and GLFences
// are all unavailable): buffered frames must still be paced onto monotonic FIFO
// VSync slots rather than draining immediately at raw wall-clock timestamps.
TEST_F(GLSurfacePresentationHelperTest,
       DisjointOrNoFencePathStillPacesBufferedFrames) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  // Report a GPU timer disjoint so CheckPendingFrames() enters the fallback
  // branch (lines 505-539).
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(1), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .Times(::testing::AnyNumber());

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(2));
  const base::TimeTicks origin = mock_runner->NowTicks();
  constexpr base::TimeDelta kVSync = base::Seconds(1) / 60;

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // Frame 1 completes at t = 2000 ms despite disjoint.
  gfx::PresentationFeedback fb1;
  {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            fb1 = fb;
            loop.Quit();
          }));
    }
    loop.Run();
  }
  EXPECT_EQ(origin, fb1.timestamp);
  EXPECT_EQ(kVSync, fb1.interval);

  // Frame 2 arrives 4 ms later while disjoint is still signaled: must defer to
  // origin + kVSync instead of draining immediately at t = 2004 ms.
  mock_runner->AdvanceMockTickClock(base::Milliseconds(4));
  gfx::PresentationFeedback fb2;
  bool fb2_ran = false;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fb2 = fb;
          fb2_ran = true;
        }));
  }
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(fb2_ran);

  mock_runner->FastForwardBy(kVSync - base::Milliseconds(4));
  ASSERT_TRUE(fb2_ran);
  EXPECT_EQ(origin + kVSync, fb2.timestamp);
  EXPECT_EQ(origin + base::Milliseconds(4), fb2.writes_done_timestamp);
}

// Covers the user journey where a GPU timer disjoint is raised mid-loop while
// reading back a timestamp query on a 50 Hz display with multiple buffered
// frames queued: queued frames must remain paced onto separate monotonic FIFO
// 20 ms VSync slots and preserve the calibrated 50 Hz interval instead of
// draining immediately with a zero interval.
TEST_F(GLSurfacePresentationHelperTest,
       MidLoopTimerDisjointStillPacesBufferedFramesAndPreservesInterval) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  bool arm_mid_loop_disjoint = false;
  bool disjoint_pending = false;
  int disjoint_signaled_count = 0;
  // Use non-zero sub-microsecond nanoseconds so timestamp precision validation
  // never classifies the synthetic timestamps as float32-quantized.
  int64_t gpu_ns = 1'000'000'123LL;

  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint* data) {
        if (disjoint_pending) {
          *data = 1;
          disjoint_pending = false;
          ++disjoint_signaled_count;
        } else {
          *data = 0;
        }
      }));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint* params) {
        *params = 1;
        if (arm_mid_loop_disjoint) {
          arm_mid_loop_disjoint = false;
          disjoint_pending = true;
        }
      }));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint64* data) { *data = gpu_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(gpu_ns);
      }));

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(1));
  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // Calibrate 50 Hz (20 ms) cadence across 8 back-pressured swaps without
  // disjoints.
  constexpr base::TimeDelta k50HzInterval = base::Milliseconds(20);
  gfx::PresentationFeedback last_fb;
  for (int i = 0; i < 9; ++i) {
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper,
          base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
            last_fb = fb;
            loop.Quit();
          }));
      if (i > 0) {
        gpu_ns += 20'000'000;
        gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
        mock_runner->AdvanceMockTickClock(k50HzInterval);
      }
    }
    loop.Run();
  }
  ASSERT_EQ(k50HzInterval, last_fb.interval);
  ASSERT_EQ(0, disjoint_signaled_count);
  const base::TimeTicks calibrated_origin = last_fb.timestamp;

  // Queue two buffered frames 4 ms after the previous presentation and trigger
  // a GPU timer disjoint during query readback inside the pending-frame loop.
  gpu_ns += 4'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock(base::Milliseconds(4));
  arm_mid_loop_disjoint = true;

  gfx::PresentationFeedback fb_a;
  bool fb_a_ran = false;
  gfx::PresentationFeedback fb_b;
  bool fb_b_ran = false;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap_a(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fb_a = fb;
          fb_a_ran = true;
        }));
  }
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap_b(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          fb_b = fb;
          fb_b_ran = true;
        }));
  }

  base::RunLoop().RunUntilIdle();
  ASSERT_EQ(1, disjoint_signaled_count);
  EXPECT_FALSE(fb_a_ran);
  EXPECT_FALSE(fb_b_ran);

  // First queued frame must present at calibrated_origin + 20 ms while the
  // second frame stays deferred for the next 20 ms slot.
  mock_runner->FastForwardBy(k50HzInterval - base::Milliseconds(4));
  ASSERT_TRUE(fb_a_ran);
  EXPECT_FALSE(fb_b_ran);
  EXPECT_EQ(calibrated_origin + k50HzInterval, fb_a.timestamp);
  EXPECT_EQ(calibrated_origin + base::Milliseconds(4),
            fb_a.writes_done_timestamp);
  EXPECT_EQ(k50HzInterval, fb_a.interval);

  // Second queued frame must present one full 20 ms slot later.
  mock_runner->FastForwardBy(k50HzInterval);
  ASSERT_TRUE(fb_b_ran);
  EXPECT_EQ(calibrated_origin + k50HzInterval * 2, fb_b.timestamp);
  EXPECT_EQ(calibrated_origin + base::Milliseconds(4),
            fb_b.writes_done_timestamp);
  EXPECT_EQ(k50HzInterval, fb_b.interval);
}

// Covers GPU context loss (MakeCurrent returning false) while buffered swap
// pacing has an armed deferred presentation check: clearing pending frames on
// MakeCurrent failure must also cancel the pacer's deferred check so no stale
// callback remains scheduled.
TEST_F(GLSurfacePresentationHelperTest,
       MakeCurrentFailureCancelsArmedBufferedDeferredCheck) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  int64_t gpu_ns = 2000LL * base::Time::kNanosecondsPerSecond;
  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint64* data) { *data = gpu_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(gpu_ns);
      }));

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(2000));
  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // Present frame 1 immediately to anchor last_presented_timestamp_.
  {
    base::RunLoop loop1;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap1(
          &helper,
          base::BindLambdaForTesting(
              [&](const gfx::PresentationFeedback&) { loop1.Quit(); }));
    }
    loop1.Run();
  }

  // Queue frame 2 only 4 ms later so buffered_pacer_ defers it and arms its
  // deferred presentation check.
  gpu_ns += 4'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock(base::Milliseconds(4));
  bool frame2_ran = false;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap2(
        &helper,
        base::BindLambdaForTesting(
            [&](const gfx::PresentationFeedback&) { frame2_ran = true; }));
  }
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(frame2_ran);
  ASSERT_TRUE(helper.buffered_pacer_for_testing()->IsDeferredCheckRunning());

  // Now fail MakeCurrent on the next check (triggered by queuing frame 3).
  // Pending frames are cleared and the armed deferred check must be canceled.
  gpu_ns += 4'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);
  mock_runner->AdvanceMockTickClock(base::Milliseconds(4));
  context_->set_fail_make_current(true);
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap3(
        &helper,
        base::BindLambdaForTesting([](const gfx::PresentationFeedback&) {}));
  }
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(helper.buffered_pacer_for_testing()->IsDeferredCheckRunning());
}

// Covers buffered swap pacing when GPUTimer timestamp precision flips to false
// while the front frame gets deferred (destroying front.timer) and a trailing
// queued frame still owns an active GPUTimer: gpu_timing_client_ must stay
// alive until the trailing timer frame is processed (so disjoint checks still
// run for it) and only switch to async EGL fences once no GPUTimer remains.
TEST_F(GLSurfacePresentationHelperTest,
       PreservesGpuTimingClientWhileTrailingFrameOwnsTimer) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  bool disjoint_pending = false;
  int disjoint_signaled_count = 0;
  int64_t current_ns = 31LL * 3600 * base::Time::kNanosecondsPerSecond + 9999;
  uint64_t truncated_query_ns = 0;

  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint* params) {
        if (disjoint_pending) {
          *params = 1;
          disjoint_pending = false;
          ++disjoint_signaled_count;
        } else {
          *params = 0;
        }
      }));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .WillRepeatedly(Invoke([&](GLuint, GLenum) {
        truncated_query_ns =
            static_cast<uint64_t>(static_cast<float>(current_ns));
      }));
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(1), Return()));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(
          Invoke([&](GLenum, GLint64* data) { *data = current_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = truncated_query_ns;
      }));

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Nanoseconds(current_ns));
  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());

  // Complete 5 frames spaced 20 ms apart so float32 quantization reaches 5/6
  // samples without triggering a calibration-mismatch disjoint.
  for (int i = 0; i < 5; ++i) {
    if (i > 0) {
      current_ns += 20'000'000;
      gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
      mock_runner->AdvanceMockTickClock(base::Milliseconds(20));
    }
    base::RunLoop loop;
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(
          &helper, base::BindLambdaForTesting(
                       [&](const gfx::PresentationFeedback&) { loop.Quit(); }));
    }
    loop.Run();
  }
  ASSERT_TRUE(timing_setup->AreTimestampQueriesPrecise());

  // Queue frame 6 and frame 7 (both own GPUTimer) 4 ms after frame 5.
  // Evaluating frame 6 confirms float32 quantization (sample 6/6), flipping
  // AreTimestampQueriesPrecise() to false without a disjoint, and defers
  // frame 6 (destroying frame6.timer while frame7.timer remains live).
  current_ns += 4'000'000;
  gpu_timing_fake_.SetCurrentCPUTime(current_ns / 1000);
  mock_runner->AdvanceMockTickClock(base::Milliseconds(4));

  bool frame6_ran = false;
  bool frame7_ran = false;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap6(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          EXPECT_FALSE(fb.failed());
          frame6_ran = true;
        }));
  }
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap7(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          EXPECT_FALSE(fb.failed());
          frame7_ran = true;
        }));
  }

  base::RunLoop().RunUntilIdle();
  ASSERT_FALSE(timing_setup->AreTimestampQueriesPrecise());
  EXPECT_FALSE(frame6_ran);
  EXPECT_FALSE(frame7_ran);
  EXPECT_EQ(0, created_syncs_.load());

  // Arm a GPU disjoint before frame 6 presents and frame 7's GPUTimer is read.
  // Because gpu_timing_client_ stayed alive for frame 7, CheckPendingFrames()
  // must detect the disjoint instead of skipping it with a null client.
  disjoint_pending = true;
  mock_runner->FastForwardBy(base::Hertz(60));
  ASSERT_TRUE(frame6_ran);
  EXPECT_EQ(1, disjoint_signaled_count);

  mock_runner->FastForwardBy(base::Hertz(60));
  ASSERT_TRUE(frame7_ran);

  // Now that no queued frame owns a GPUTimer, gpu_timing_client_ is cleared
  // and frame 8 switches to async EGLFenceWaitState.
  mock_runner->AdvanceMockTickClock(base::Hertz(60));
  base::RunLoop frame8_loop;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap8(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          EXPECT_FALSE(fb.failed());
          frame8_loop.Quit();
        }));
  }
  frame8_loop.Run();
  EXPECT_EQ(1, created_syncs_.load());
  EXPECT_EQ(1, destroyed_syncs_.load());
}

// Covers high-refresh displays without a VSyncProvider when buffered swap
// pacing has an authoritative nominal VSync interval faster than 60 Hz:
// ScheduleCheckPendingFrames() must poll at the pacer's effective nominal
// interval rather than falling back to a hardcoded 60 Hz (16.67 ms) cadence.
TEST_F(GLSurfacePresentationHelperTest,
       ScheduleCheckPendingFramesUsesBufferedPacerNominalInterval) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  int poll_count = 0;
  constexpr int kUnreadyPolls = 5;
  int64_t gpu_ns = 2000LL * base::Time::kNanosecondsPerSecond;

  EXPECT_CALL(
      *gl_, GetQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<2>(64), Return()));
  EXPECT_CALL(*gl_, GetIntegerv(GL_GPU_DISJOINT_EXT, NotNull()))
      .WillRepeatedly(DoAll(SetArgPointee<1>(0), Return()));
  EXPECT_CALL(*gl_, GenQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLGenQueries));
  EXPECT_CALL(*gl_, DeleteQueries(1, NotNull()))
      .WillRepeatedly(
          Invoke(&gpu_timing_fake_, &GPUTimingFake::FakeGLDeleteQueries));
  EXPECT_CALL(*gl_, QueryCounter(_, GL_TIMESTAMP_EXT))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(*gl_, GetQueryObjectuiv(_, GL_QUERY_RESULT_AVAILABLE, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint* params) {
        ++poll_count;
        *params = (poll_count > kUnreadyPolls) ? 1 : 0;
      }));
  EXPECT_CALL(*gl_, GetInteger64v(GL_TIMESTAMP_EXT, NotNull()))
      .WillRepeatedly(Invoke([&](GLenum, GLint64* data) { *data = gpu_ns; }));
  EXPECT_CALL(*gl_, GetQueryObjectui64v(_, GL_QUERY_RESULT, NotNull()))
      .WillRepeatedly(Invoke([&](GLuint, GLenum, GLuint64* params) {
        *params = static_cast<GLuint64>(gpu_ns);
      }));

  scoped_refptr<GPUTimingClient> timing_setup =
      context_->CreateGPUTimingClient();
  timing_setup->SetCpuTimeForTesting(
      base::BindRepeating(&GPUTimingFake::GetFakeCPUTime));
  gpu_timing_fake_.SetCurrentCPUTime(gpu_ns / 1000);

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(2000));
  base::TestMockTimeTaskRunner::ScopedContext scoped_context(mock_runner);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  // Use a 2 ms nominal interval so each poll delay stays <= 2 ms in mock time
  // instead of falling back to a hardcoded 60 Hz (16.67 ms) interval.
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.SetNominalVSyncIntervalForTesting(base::Milliseconds(2));
  helper.OnMakeCurrent(context_.get(), surface_.get());

  const base::TimeTicks start = mock_runner->NowTicks();
  bool received_cb = false;
  gfx::PresentationFeedback received;
  {
    GLSurfacePresentationHelper::ScopedSwapBuffers swap(
        &helper,
        base::BindLambdaForTesting([&](const gfx::PresentationFeedback& fb) {
          received = fb;
          received_cb = true;
        }));
  }
  for (int i = 0; i < 16 && !received_cb && mock_runner->HasPendingTask();
       ++i) {
    const base::TimeDelta delay = mock_runner->NextPendingTaskDelay();
    EXPECT_LE(delay, base::Milliseconds(2));
    mock_runner->FastForwardBy(delay);
  }
  const base::TimeDelta elapsed = mock_runner->NowTicks() - start;

  ASSERT_TRUE(received_cb);
  EXPECT_FALSE(received.failed());
  EXPECT_GT(poll_count, kUnreadyPolls);
  EXPECT_LE(elapsed, base::Milliseconds(12));
}

// Covers experiment ablation arms where kCobaltBufferedSwapPacing is enabled
// with CobaltBufferedSwapPacing_presentation_pacer=false:
// GLSurfacePresentationHelper must not allocate CobaltBufferedPresentationPacer
// so 3-buffer scheduling can be evaluated with raw presentation timestamps.
TEST_F(GLSurfacePresentationHelperTest,
       PresentationPacerFeatureParamFalseDisablesPacer) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeatureWithParameters(
      features::kCobaltBufferedSwapPacing,
      {{"CobaltBufferedSwapPacing_presentation_pacer", "false"}});

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  EXPECT_EQ(nullptr, helper.buffered_pacer_for_testing());
}

// Minimal NativeViewGLSurfaceEGL subclass overriding
// GetVSyncEnabledSwapInterval() to simulate a platform configured with swap
// interval > 1 (for example 30 Hz via swap interval 2 on a 60 Hz display).
// Lifetime and ownership: Ref-counted via GLSurface and scoped to the test.
// Threading model: Single-threaded on the test's main/GPU sequence.
class FakeSwapIntervalGLSurfaceEGL : public NativeViewGLSurfaceEGL {
 public:
  FakeSwapIntervalGLSurfaceEGL(GLDisplayEGL* display, int swap_interval)
      : NativeViewGLSurfaceEGL(display,
                               static_cast<EGLNativeWindowType>(0),
                               nullptr),
        swap_interval_(swap_interval) {}

 protected:
  ~FakeSwapIntervalGLSurfaceEGL() override = default;
  int GetVSyncEnabledSwapInterval() const override { return swap_interval_; }

 private:
  const int swap_interval_;
};

// Covers platforms where GetVSyncEnabledSwapInterval() >= 1 vs. 0:
// swap interval 1 and 2 both advertise 3 buffers and keep buffered pacing
// active (scaled by swap interval), while swap interval 0 disables it.
TEST_F(GLSurfacePresentationHelperTest,
       SwapIntervalControlsBufferCountAndPresentationPacer) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  auto surface_interval_0 = base::MakeRefCounted<FakeSwapIntervalGLSurfaceEGL>(
      display_egl_.get(), /*swap_interval=*/0);
  auto surface_interval_1 = base::MakeRefCounted<FakeSwapIntervalGLSurfaceEGL>(
      display_egl_.get(), /*swap_interval=*/1);
  auto surface_interval_2 = base::MakeRefCounted<FakeSwapIntervalGLSurfaceEGL>(
      display_egl_.get(), /*swap_interval=*/2);
  EXPECT_EQ(2, surface_interval_0->GetBufferCount());
  EXPECT_EQ(3, surface_interval_1->GetBufferCount());
  EXPECT_EQ(3, surface_interval_2->GetBufferCount());

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());
  helper.SetSwapInterval(2);
  EXPECT_EQ((base::Seconds(1) / 60) * 2,
            helper.buffered_pacer_for_testing()->EffectiveNominalVSyncInterval());
  helper.DisableBufferedPacing();
  EXPECT_EQ(nullptr, helper.buffered_pacer_for_testing());
}

// Covers drivers (such as Wayland-EGL / Mali) where eglSwapBuffers completes in
// < 1 ms because VSync back-pressure blocks inside dequeueBuffer() during GPU
// paint: OnBeginPaint() to PostSwapBuffers() measures the blocking duration so
// true 30 Hz VSync locks while unblocked 30 fps overlays are ignored.
TEST_F(GLSurfacePresentationHelperTest,
       OnBeginPaintDetectsDequeueBufferBackpressureWithFastSwap) {
  base::test::ScopedFeatureList features;
  features.InitAndEnableFeature(features::kCobaltBufferedSwapPacing);

  auto mock_runner = base::MakeRefCounted<base::TestMockTimeTaskRunner>(
      base::TestMockTimeTaskRunner::Type::kStandalone);
  mock_runner->AdvanceMockTickClock(base::Seconds(10));
  base::TestMockTimeTaskRunner::ScopedContext scoped_context(mock_runner);

  GLSurfacePresentationHelper helper(nullptr /* vsync_provider */);
  helper.SetClockAndTaskRunnerForTesting(mock_runner->GetMockTickClock(),
                                         mock_runner);
  helper.OnMakeCurrent(context_.get(), surface_.get());
  ASSERT_NE(nullptr, helper.buffered_pacer_for_testing());

  // 1. Source-limited 30 fps overlay: paint+swap takes only 3 ms on 33.33 ms
  // cadence -> must not lock onto 30 Hz.
  for (int i = 0; i < 10; ++i) {
    mock_runner->AdvanceMockTickClock(base::Microseconds(30333));
    helper.OnBeginPaint();
    mock_runner->AdvanceMockTickClock(base::Microseconds(2600));
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(&helper,
                                                         base::DoNothing());
      mock_runner->AdvanceMockTickClock(base::Microseconds(400));
    }
  }
  EXPECT_EQ(
      base::Seconds(1) / 60,
      helper.buffered_pacer_for_testing()->EffectiveNominalVSyncInterval());

  // 2. True 30 Hz VSync with fast 0.4 ms swap and 31 ms dequeueBuffer block in
  // draw -> locks cleanly to 30 Hz.
  for (int i = 0; i < 9; ++i) {
    mock_runner->AdvanceMockTickClock(base::Microseconds(1933));
    helper.OnBeginPaint();
    mock_runner->AdvanceMockTickClock(base::Milliseconds(31));
    {
      GLSurfacePresentationHelper::ScopedSwapBuffers swap(&helper,
                                                         base::DoNothing());
      mock_runner->AdvanceMockTickClock(base::Microseconds(400));
    }
  }
  EXPECT_EQ(
      base::Seconds(1) / 30,
      helper.buffered_pacer_for_testing()->EffectiveNominalVSyncInterval());
}

}  // namespace
}  // namespace gl

#endif  // BUILDFLAG(IS_COBALT) && !BUILDFLAG(IS_ANDROID)
