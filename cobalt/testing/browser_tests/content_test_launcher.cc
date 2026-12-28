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

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/i18n/icu_util.h"
#include "base/process/memory.h"
#include "base/system/sys_info.h"
#include "base/test/launcher/test_launcher.h"
#include "base/test/test_suite.h"
#include "base/test/test_timeouts.h"
#include "build/build_config.h"
#include "cobalt/shell/common/shell_switches.h"
#include "cobalt/testing/browser_tests/content_browser_test_shell_main_delegate.h"
#include "content/public/common/content_switches.h"
#include "content/public/test/content_test_suite_base.h"
#include "content/public/test/test_launcher.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/buildflags.h"
#include "ui/base/ui_base_switches.h"

#if BUILDFLAG(IS_IOS_TVOS)
#include <memory>
#include <tuple>

#include "base/debug/leak_annotations.h"
#include "starboard/common/command_line.h"             // nogncheck
#include "starboard/tvos/shared/application_darwin.h"  // nogncheck
#endif

namespace content {

class ContentBrowserTestSuite : public ContentTestSuiteBase {
 public:
  ContentBrowserTestSuite(int argc, char** argv)
      : ContentTestSuiteBase(argc, argv) {}

  ContentBrowserTestSuite(const ContentBrowserTestSuite&) = delete;
  ContentBrowserTestSuite& operator=(const ContentBrowserTestSuite&) = delete;

  ~ContentBrowserTestSuite() override {}

 protected:
  void Initialize() override {
    // Browser tests are expected not to tear-down various globals.
    base::TestSuite::DisableCheckForLeakedGlobals();

    ContentTestSuiteBase::Initialize();

#if BUILDFLAG(IS_ANDROID)
    RegisterInProcessThreads();
#endif

#if BUILDFLAG(IS_IOS_TVOS)
    // Some tests indirectly invoke starboard::Application::Get(), and on tvOS
    // the Application instance needs to be created manually from the Cobalt
    // layer.
    starboard_application_ = std::make_unique<starboard::ApplicationDarwin>(
        std::make_unique<starboard::CommandLine>(
            base::CommandLine::ForCurrentProcess()->argv()));
#endif
  }

#if BUILDFLAG(IS_IOS_TVOS)
 private:
  std::unique_ptr<starboard::ApplicationDarwin> starboard_application_;
#endif
};

class ContentTestLauncherDelegate : public TestLauncherDelegate {
 public:
  ContentTestLauncherDelegate() {}

  ContentTestLauncherDelegate(const ContentTestLauncherDelegate&) = delete;
  ContentTestLauncherDelegate& operator=(const ContentTestLauncherDelegate&) =
      delete;

  ~ContentTestLauncherDelegate() override {}

  int RunTestSuite(int argc, char** argv) override {
#if BUILDFLAG(IS_IOS_TVOS)
    auto test_suite = std::make_unique<ContentBrowserTestSuite>(argc, argv);
    int result = test_suite->Run();
    if (base::TestSuite::ShouldSkipGlobalTeardownForLeakedThreads()) {
      // ShellMainDelegate::RunProcess leaks BrowserMainRunner on tvOS, so
      // background browser threads remain active until process exit. Leak
      // ContentBrowserTestSuite so ~ContentBrowserTestSuite() and ~TestSuite()
      // do not tear down starboard_application_ (including its audio sink),
      // base::AtExitManager, or base::CommandLine underneath them.
      ANNOTATE_LEAKING_OBJECT_PTR(test_suite.get());
      std::ignore = test_suite.release();
    }
    return result;
#else
    return ContentBrowserTestSuite(argc, argv).Run();
#endif
  }

  std::string GetUserDataDirectoryCommandLineSwitch() override {
    return switches::kContentShellUserDataDir;
  }

 protected:
#if !BUILDFLAG(IS_ANDROID)
  ContentMainDelegate* CreateContentMainDelegate() override {
    return new ContentBrowserTestShellMainDelegate();
  }
#endif
};

}  // namespace content

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  size_t parallel_jobs = base::NumParallelJobs(/*cores_per_job=*/2);
  if (parallel_jobs == 0U) {
    return 1;
  }

  content::ContentTestLauncherDelegate launcher_delegate;
  return LaunchTests(&launcher_delegate, parallel_jobs, argc,
                     const_cast<char**>(argv));
}
