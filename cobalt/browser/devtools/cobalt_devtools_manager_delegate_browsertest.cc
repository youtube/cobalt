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

#include "cobalt/browser/devtools/cobalt_devtools_manager_delegate.h"

#include <string>
#include <utility>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/values.h"
#include "cobalt/browser/switches.h"
#include "cobalt/testing/browser_tests/browser/test_shell.h"
#include "cobalt/testing/browser_tests/content_browser_test.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "content/public/test/test_devtools_protocol_client.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace cobalt {

class CobaltDevToolsManagerDelegateBrowserTest
    : public content::ContentBrowserTest,
      public content::TestDevToolsProtocolClient {
 protected:
  void SetUpOnMainThread() override {
    content::ContentBrowserTest::SetUpOnMainThread();
    ASSERT_TRUE(
        content::NavigateToURL(shell()->web_contents(), GURL("about:blank")));
    AttachToWebContents(shell()->web_contents());
  }

  void TearDownOnMainThread() override {
    DetachProtocolClient();
    content::ContentBrowserTest::TearDownOnMainThread();
  }

  void SetNativeLogging(bool enabled) {
    ASSERT_TRUE(SendCommandSync("Cobalt.setNativeLogging",
                                base::Value::Dict().Set("enabled", enabled)));
  }

  static bool HasText(const std::string& text,
                      const base::Value::Dict& params) {
    return *params.FindStringByDottedPath("entry.text") == text;
  }

  base::Value::Dict WaitForLine(const std::string& text) {
    base::Value::Dict params = WaitForMatchingNotification(
        "Log.entryAdded",
        base::BindRepeating(&CobaltDevToolsManagerDelegateBrowserTest::HasText,
                            text));
    return std::move(*params.FindDict("entry"));
  }

  bool ReceivedLine(const std::string& text) {
    return HasExistingNotificationMatching(
        [&text](const base::Value::Dict& notification) {
          return *notification.FindString("method") == "Log.entryAdded" &&
                 HasText(text, *notification.FindDict("params"));
        });
  }
};

IN_PROC_BROWSER_TEST_F(CobaltDevToolsManagerDelegateBrowserTest,
                       SendsLinesWhileEnabled) {
  SendCommandSync("Log.enable");
  LOG(INFO) << "before";
  SetNativeLogging(true);
  LOG(WARNING) << "during";
  const int line = __LINE__ - 1;

  const base::Value::Dict entry = WaitForLine("[Cobalt] during");
  EXPECT_EQ(*entry.FindString("source"), "other");
  EXPECT_EQ(*entry.FindString("level"), "warning");
  EXPECT_EQ(*entry.FindString("url"),
            "cobalt_devtools_manager_delegate_browsertest.cc");
  EXPECT_EQ(entry.FindInt("lineNumber"), line - 1);

  SetNativeLogging(false);
  LOG(INFO) << "after";
  SetNativeLogging(true);
  LOG(INFO) << "last";
  WaitForLine("[Cobalt] last");
  EXPECT_FALSE(ReceivedLine("[Cobalt] before"));
  EXPECT_FALSE(ReceivedLine("[Cobalt] after"));
}

IN_PROC_BROWSER_TEST_F(CobaltDevToolsManagerDelegateBrowserTest,
                       ReplaysLastLinesToNewClient) {
  SendCommandSync("Log.enable");
  SetNativeLogging(true);
  LOG(INFO) << "oldest";
  for (size_t i = 0; i < CobaltDevToolsManagerDelegate::kMaxBacklog; ++i) {
    LOG(INFO) << "line " << i;
  }
  const std::string last =
      "[Cobalt] line " +
      base::NumberToString(CobaltDevToolsManagerDelegate::kMaxBacklog - 1);
  WaitForLine(last);
  DetachProtocolClient();
  ClearNotifications();

  AttachToWebContents(shell()->web_contents());
  SendCommandSync("Log.enable");
  WaitForLine(last);
  EXPECT_FALSE(ReceivedLine("[Cobalt] oldest"));
}

IN_PROC_BROWSER_TEST_F(CobaltDevToolsManagerDelegateBrowserTest,
                       RejectsInvalidParams) {
  SendCommandSync("Cobalt.setNativeLogging");
  ASSERT_TRUE(error());
  EXPECT_EQ(*error()->FindString("message"), "'enabled' must be a boolean");
}

class CobaltDevToolsManagerDelegateSwitchBrowserTest
    : public CobaltDevToolsManagerDelegateBrowserTest {
 protected:
  void SetUpCommandLine(base::CommandLine* command_line) override {
    CobaltDevToolsManagerDelegateBrowserTest::SetUpCommandLine(command_line);
    command_line->AppendSwitch(switches::kEnableDevToolsNativeLogs);
  }
};

IN_PROC_BROWSER_TEST_F(CobaltDevToolsManagerDelegateSwitchBrowserTest,
                       SendsLinesFromStartup) {
  LOG(INFO) << "logged before Log.enable";
  SendCommandSync("Log.enable");
  WaitForLine("[Cobalt] logged before Log.enable");
}

}  // namespace cobalt
