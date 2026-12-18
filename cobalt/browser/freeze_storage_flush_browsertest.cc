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

#include <string>

#include "base/android/jni_android.h"
#include "base/android/jni_string.h"
#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/scoped_feature_list.h"
#include "base/time/time.h"
#include "cobalt/browser/features.h"
#include "cobalt/browser/freeze_storage_flush_observer.h"
#include "cobalt/browser/lifecycle/cobalt_lifecycle_manager.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "cobalt/testing/browser_tests/content_browser_test_utils.h"
#include "cobalt/testing/browser_tests/content_browsertests_jni_headers/FreezeStorageFlushTestHelper_jni.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {

namespace {

class TestFreezeAckWaiter : public CobaltLifecycleManagerObserver {
 public:
  explicit TestFreezeAckWaiter(content::WebContents* web_contents)
      : web_contents_(web_contents) {
    CobaltLifecycleManager::GetInstance()->AddObserver(this);
  }

  ~TestFreezeAckWaiter() override {
    CobaltLifecycleManager::GetInstance()->RemoveObserver(this);
  }

  void Wait() {
    if (!frozen_) {
      run_loop_.Run();
    }
  }

  bool frozen() const { return frozen_; }

  // CobaltLifecycleManagerObserver:
  void OnAllFramesVisible(content::WebContents* web_contents) override {}

  void OnAllFramesFrozen(content::WebContents* web_contents) override {
    if (web_contents == web_contents_) {
      frozen_ = true;
      run_loop_.Quit();
    }
  }

 private:
  raw_ptr<content::WebContents> web_contents_;
  bool frozen_ = false;
  base::RunLoop run_loop_;
};

void PumpLooperFor(base::TimeDelta duration) {
  base::RunLoop run_loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), duration);
  run_loop.Run();
}

}  // namespace

class FreezeStorageFlushBrowserTestBase : public content::ContentBrowserTest {
 public:
  FreezeStorageFlushBrowserTestBase() = default;
  ~FreezeStorageFlushBrowserTestBase() override = default;

  void SetUpOnMainThread() override {
    content::ContentBrowserTest::SetUpOnMainThread();
    ASSERT_TRUE(embedded_test_server()->Start());
    FreezeStorageFlushObserver::GetInstance()->ResetForTesting();
    Java_FreezeStorageFlushTestHelper_reset(
        base::android::AttachCurrentThread());
  }

  void TearDownOnMainThread() override {
    Java_FreezeStorageFlushTestHelper_reset(
        base::android::AttachCurrentThread());
    FreezeStorageFlushObserver::GetInstance()->ResetForTesting();
    content::ContentBrowserTest::TearDownOnMainThread();
  }
};

class FreezeStorageFlushDefaultBrowserTest
    : public FreezeStorageFlushBrowserTestBase {};

class FreezeStorageFlushEnabledBrowserTest
    : public FreezeStorageFlushBrowserTestBase {
 public:
  FreezeStorageFlushEnabledBrowserTest() {
    feature_list_.InitAndEnableFeature(features::kCobaltFlushStorageOnFreeze);
  }
  ~FreezeStorageFlushEnabledBrowserTest() override = default;

 private:
  base::test::ScopedFeatureList feature_list_;
};

class FreezeStorageFlushDisabledBrowserTest
    : public FreezeStorageFlushBrowserTestBase {
 public:
  FreezeStorageFlushDisabledBrowserTest() {
    feature_list_.InitAndDisableFeature(features::kCobaltFlushStorageOnFreeze);
  }
  ~FreezeStorageFlushDisabledBrowserTest() override = default;

 private:
  base::test::ScopedFeatureList feature_list_;
};

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushDefaultBrowserTest,
                       EnabledByDefault_JniReturnsTrue) {
  EXPECT_TRUE(
      base::FeatureList::IsEnabled(features::kCobaltFlushStorageOnFreeze));
  JNIEnv* env = base::android::AttachCurrentThread();
  EXPECT_TRUE(
      Java_FreezeStorageFlushTestHelper_isFlushStorageOnFreezeEnabled(env));
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushDisabledBrowserTest,
                       FeatureDisabled_JniReturnsFalse) {
  EXPECT_FALSE(
      base::FeatureList::IsEnabled(features::kCobaltFlushStorageOnFreeze));
  JNIEnv* env = base::android::AttachCurrentThread();
  EXPECT_FALSE(
      Java_FreezeStorageFlushTestHelper_isFlushStorageOnFreezeEnabled(env));
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushEnabledBrowserTest,
                       EndToEndDelayedFreeze_FlagOn_FreezesAndFlushesStorage) {
  ASSERT_TRUE(content::NavigateToURL(
      shell(), embedded_test_server()->GetURL("/title1.html")));
  ASSERT_TRUE(content::ExecJs(shell()->web_contents(),
                              "document.cookie = 'grace_cookie=1; path=/';"
                              "localStorage.setItem('grace_key', '1');"
                              "document.addEventListener('freeze', () => {"
                              "  document.cookie = 'freeze_cookie=1; path=/';"
                              "  localStorage.setItem('freeze_key', '1');"
                              "});"));

  shell()->web_contents()->WasHidden();

  int flush_count = 0;
  base::RunLoop flush_loop;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating(
          [](int* count, base::RepeatingClosure quit) {
            ++(*count);
            quit.Run();
          },
          &flush_count, flush_loop.QuitClosure()));

  TestFreezeAckWaiter waiter(shell()->web_contents());
  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);

  waiter.Wait();
  flush_loop.Run();

  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
  EXPECT_EQ(nullptr,
            FreezeStorageFlushObserver::GetInstance()->pending_web_contents());

  shell()->web_contents()->SetPageFrozen(false);
  shell()->web_contents()->WasShown();

  EXPECT_EQ(true, content::EvalJs(shell()->web_contents(),
                                  "document.cookie.includes('grace_cookie=1')"
                                  " && localStorage.getItem('grace_key') === "
                                  "'1'"));
  EXPECT_EQ(true, content::EvalJs(shell()->web_contents(),
                                  "document.cookie.includes('freeze_cookie=1')"
                                  " && localStorage.getItem('freeze_key') === "
                                  "'1'"));
}

IN_PROC_BROWSER_TEST_F(
    FreezeStorageFlushDisabledBrowserTest,
    EndToEndDelayedFreeze_FlagOff_FreezesWithoutObserverFlush) {
  ASSERT_TRUE(content::NavigateToURL(
      shell(), embedded_test_server()->GetURL("/title1.html")));
  ASSERT_TRUE(content::ExecJs(shell()->web_contents(),
                              "document.cookie = 'grace_cookie=1; path=/';"
                              "localStorage.setItem('grace_key', '1');"
                              "document.addEventListener('freeze', () => {"
                              "  document.cookie = 'freeze_cookie=1; path=/';"
                              "  localStorage.setItem('freeze_key', '1');"
                              "});"));

  shell()->web_contents()->WasHidden();

  int flush_count = 0;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating([](int* count) { ++(*count); }, &flush_count));

  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);

  // Wait for the delayed Java Handler runnable to fire and for Blink to
  // process the resulting webContents.onFreeze() IPC.
  while (Java_FreezeStorageFlushTestHelper_hasPendingFreeze(env)) {
    PumpLooperFor(base::Milliseconds(25));
  }
  PumpLooperFor(base::Milliseconds(100));

  EXPECT_EQ(0, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());

  shell()->web_contents()->SetPageFrozen(false);
  shell()->web_contents()->WasShown();

  EXPECT_EQ(true, content::EvalJs(shell()->web_contents(),
                                  "document.cookie.includes('grace_cookie=1')"
                                  " && localStorage.getItem('grace_key') === "
                                  "'1'"));
  EXPECT_EQ(true, content::EvalJs(shell()->web_contents(),
                                  "document.cookie.includes('freeze_cookie=1')"
                                  " && localStorage.getItem('freeze_key') === "
                                  "'1'"));
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushEnabledBrowserTest,
                       DelayedFreeze_NullWebContents_FlushesSafelyNoException) {
  int flush_count = 0;
  base::RunLoop flush_loop;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating(
          [](int* count, base::RepeatingClosure quit) {
            ++(*count);
            quit.Run();
          },
          &flush_count, flush_loop.QuitClosure()));

  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);
  // Simulate activity teardown clearing active WebContents before freeze fires.
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(env, nullptr);

  flush_loop.Run();

  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(Java_FreezeStorageFlushTestHelper_hasPendingFreeze(env));
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushDisabledBrowserTest,
                       DelayedFreeze_NullWebContents_NoOpNoException) {
  int flush_count = 0;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating([](int* count) { ++(*count); }, &flush_count));

  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(env, nullptr);

  PumpLooperFor(base::Milliseconds(150));

  EXPECT_EQ(0, flush_count);
  EXPECT_FALSE(Java_FreezeStorageFlushTestHelper_hasPendingFreeze(env));
}

IN_PROC_BROWSER_TEST_F(
    FreezeStorageFlushEnabledBrowserTest,
    DestroyedWebContentsBeforeFreeze_FlagOn_FlushesSafelyNoException) {
  content::TestShell* second_shell = CreateBrowser();
  ASSERT_TRUE(content::NavigateToURL(
      second_shell, embedded_test_server()->GetURL("/title1.html")));
  second_shell->web_contents()->WasHidden();

  int flush_count = 0;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating([](int* count) { ++(*count); }, &flush_count));

  JNIEnv* env = base::android::AttachCurrentThread();
  // Retain the Java WebContents reference, then destroy native WebContents.
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, second_shell->web_contents()->GetJavaWebContents());
  second_shell->Close();
  base::RunLoop().RunUntilIdle();

  std::string exception = base::android::ConvertJavaStringToUTF8(
      env,
      Java_FreezeStorageFlushTestHelper_freezeActiveWebContentsCatchingRuntimeException(
          env));
  EXPECT_TRUE(exception.empty()) << "Unexpected exception: " << exception;
  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
}

IN_PROC_BROWSER_TEST_F(
    FreezeStorageFlushDisabledBrowserTest,
    DestroyedWebContentsBeforeFreeze_FlagOff_NoOpNoException) {
  content::TestShell* second_shell = CreateBrowser();
  ASSERT_TRUE(content::NavigateToURL(
      second_shell, embedded_test_server()->GetURL("/title1.html")));
  second_shell->web_contents()->WasHidden();

  JNIEnv* env = base::android::AttachCurrentThread();
  // Retain a stale Java WebContents reference, then destroy native WebContents.
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, second_shell->web_contents()->GetJavaWebContents());
  second_shell->Close();
  base::RunLoop().RunUntilIdle();

  // BackgroundFreezeController guards !webContents.isDestroyed() before calling
  // WebContents.onFreeze(), avoiding WebContentsImpl.checkNotDestroyed()'s
  // IllegalStateException on a stale reference.
  std::string exception = base::android::ConvertJavaStringToUTF8(
      env,
      Java_FreezeStorageFlushTestHelper_freezeActiveWebContentsCatchingRuntimeException(
          env));
  EXPECT_TRUE(exception.empty()) << "Unexpected exception: " << exception;
}

IN_PROC_BROWSER_TEST_F(
    FreezeStorageFlushEnabledBrowserTest,
    DestroyedWebContentsAfterFreezeBeforeAck_FlushesAndUnregisters) {
  content::TestShell* second_shell = CreateBrowser();
  ASSERT_TRUE(content::NavigateToURL(
      second_shell, embedded_test_server()->GetURL("/title1.html")));
  second_shell->web_contents()->WasHidden();

  int flush_count = 0;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating([](int* count) { ++(*count); }, &flush_count));

  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, second_shell->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_freezeActiveWebContents(env);
  second_shell->Close();
  base::RunLoop().RunUntilIdle();

  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
  EXPECT_EQ(nullptr,
            FreezeStorageFlushObserver::GetInstance()->pending_web_contents());
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushEnabledBrowserTest,
                       ScheduleThenCancel_DoesNotFreezeOrFlush) {
  ASSERT_TRUE(content::NavigateToURL(
      shell(), embedded_test_server()->GetURL("/title1.html")));
  shell()->web_contents()->WasHidden();

  int flush_count = 0;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating([](int* count) { ++(*count); }, &flush_count));

  TestFreezeAckWaiter waiter(shell()->web_contents());
  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);
  EXPECT_TRUE(Java_FreezeStorageFlushTestHelper_hasPendingFreeze(env));
  Java_FreezeStorageFlushTestHelper_cancelPendingFreeze(env);
  EXPECT_FALSE(Java_FreezeStorageFlushTestHelper_hasPendingFreeze(env));

  PumpLooperFor(base::Milliseconds(150));

  EXPECT_EQ(0, flush_count);
  EXPECT_FALSE(waiter.frozen());
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
}

IN_PROC_BROWSER_TEST_F(FreezeStorageFlushEnabledBrowserTest,
                       OverlappingScheduleFreeze_ReplacesPreviousRunnable) {
  ASSERT_TRUE(content::NavigateToURL(
      shell(), embedded_test_server()->GetURL("/title1.html")));
  shell()->web_contents()->WasHidden();

  int flush_count = 0;
  base::RunLoop flush_loop;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating(
          [](int* count, base::RepeatingClosure quit) {
            ++(*count);
            quit.Run();
          },
          &flush_count, flush_loop.QuitClosure()));

  TestFreezeAckWaiter waiter(shell()->web_contents());
  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/200);
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);

  waiter.Wait();
  flush_loop.Run();
  // Pump past the first (cancelled) 200ms deadline to ensure it does not fire.
  PumpLooperFor(base::Milliseconds(200));

  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
}

IN_PROC_BROWSER_TEST_F(
    FreezeStorageFlushEnabledBrowserTest,
    DelayedFreezeWhileVisible_FlagOn_GuardsSetPageFrozenAndFlushes) {
  ASSERT_TRUE(content::NavigateToURL(
      shell(), embedded_test_server()->GetURL("/title1.html")));
  // Intentionally keep WebContents VISIBLE to exercise the
  // Visibility::VISIBLE guard before WebContentsImpl::SetPageFrozen(true).

  int flush_count = 0;
  base::RunLoop flush_loop;
  FreezeStorageFlushObserver::GetInstance()->SetFlushCallbackForTesting(
      base::BindRepeating(
          [](int* count, base::RepeatingClosure quit) {
            ++(*count);
            quit.Run();
          },
          &flush_count, flush_loop.QuitClosure()));

  JNIEnv* env = base::android::AttachCurrentThread();
  Java_FreezeStorageFlushTestHelper_setActiveWebContents(
      env, shell()->web_contents()->GetJavaWebContents());
  Java_FreezeStorageFlushTestHelper_scheduleFreeze(env, /*delayMs=*/50);

  flush_loop.Run();

  EXPECT_EQ(1, flush_count);
  EXPECT_FALSE(FreezeStorageFlushObserver::GetInstance()->is_observing());
  EXPECT_EQ(nullptr,
            FreezeStorageFlushObserver::GetInstance()->pending_web_contents());
}

}  // namespace cobalt
