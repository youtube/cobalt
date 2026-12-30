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

#include "cobalt/browser/devtools/log_forwarder.h"

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/thread_pool.h"
#include "base/test/task_environment.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace {

using ::testing::ElementsAre;
using ::testing::Field;

auto TextIs(std::string_view text) {
  return Field(&LogForwarder::Entry::text, std::string(text));
}

class LogForwarderTest : public testing::Test {
 protected:
  LogForwarderTest() {
    LogForwarder::GetInstance().Start();
    SetSink();
  }
  ~LogForwarderTest() override { LogForwarder::GetInstance().Stop(); }

  void SetSink() {
    LogForwarder::GetInstance().SetSink(base::BindRepeating(
        &LogForwarderTest::OnEntries, base::Unretained(this)));
  }

  // Calls the installed handler like LOG() does, without printing the line.
  static bool Log(const std::string& text, const char* file = "a/b.cc") {
    return logging::GetLogMessageHandler()(logging::LOGGING_INFO, file, 7,
                                           /*message_start=*/0, text);
  }

  void Flush() { task_environment_.FastForwardBy(base::Seconds(1)); }

  virtual void OnEntries(std::vector<LogForwarder::Entry> entries) {
    entries_.insert(entries_.end(), std::make_move_iterator(entries.begin()),
                    std::make_move_iterator(entries.end()));
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  std::vector<LogForwarder::Entry> entries_;
};

TEST_F(LogForwarderTest, ForwardsLogMacro) {
  LOG(WARNING) << "first";
  const int line = __LINE__ - 1;
  LOG(INFO) << "second";
  Flush();

  ASSERT_THAT(entries_, ElementsAre(TextIs("first"), TextIs("second")));
  EXPECT_EQ(entries_[0].severity, logging::LOGGING_WARNING);
  EXPECT_EQ(entries_[0].file, "log_forwarder_unittest.cc");
  EXPECT_EQ(entries_[0].line, line);
  EXPECT_EQ(entries_[1].severity, logging::LOGGING_INFO);
}

TEST_F(LogForwarderTest, ForwardsFromOtherThreads) {
  base::ThreadPool::PostTask(FROM_HERE, base::BindOnce([] { Log("pool"); }));
  Flush();
  EXPECT_THAT(entries_, ElementsAre(TextIs("pool")));
}

TEST_F(LogForwarderTest, LeavesLinesToThePlatform) {
  EXPECT_FALSE(Log("line"));
}

TEST_F(LogForwarderTest, IgnoresPageConsoleMessages) {
  Log("from console.log()", "CONSOLE");
  Flush();
  EXPECT_TRUE(entries_.empty());
}

TEST_F(LogForwarderTest, DropsOldestLinesWhenFull) {
  for (size_t i = 0; i < LogForwarder::kMaxQueuedEntries + 3; ++i) {
    Log(base::NumberToString(i));
  }
  Flush();
  ASSERT_EQ(entries_.size(), LogForwarder::kMaxQueuedEntries + 1);
  EXPECT_EQ(entries_[0].text, "3 log lines dropped");
  EXPECT_EQ(entries_[1].text, "3");
}

TEST_F(LogForwarderTest, CleansUpText) {
  Log("bad \xff utf-8");
  Log(std::string(LogForwarder::kMaxTextBytes + 1, 'x'));
  Flush();
  EXPECT_THAT(entries_,
              ElementsAre(TextIs("bad \xef\xbf\xbd utf-8"),
                          TextIs(std::string(LogForwarder::kMaxTextBytes, 'x') +
                                 "...")));
}

TEST_F(LogForwarderTest, KeepsLinesUntilThereIsASink) {
  LogForwarder::GetInstance().Stop();
  LogForwarder::GetInstance().Start();
  Log("early");
  Flush();
  EXPECT_TRUE(entries_.empty());

  SetSink();
  Log("late");
  Flush();
  EXPECT_THAT(entries_, ElementsAre(TextIs("early"), TextIs("late")));
}

TEST_F(LogForwarderTest, StopsAndRestarts) {
  Log("discarded");
  LogForwarder::GetInstance().Stop();
  EXPECT_EQ(logging::GetLogMessageHandler(), nullptr);
  Flush();
  EXPECT_TRUE(entries_.empty());

  LogForwarder::GetInstance().Start();
  SetSink();
  Log("captured");
  Flush();
  EXPECT_THAT(entries_, ElementsAre(TextIs("captured")));
}

class LogForwarderLoggingSinkTest : public LogForwarderTest {
 protected:
  void OnEntries(std::vector<LogForwarder::Entry> entries) override {
    Log("from the sink");
    LogForwarderTest::OnEntries(std::move(entries));
  }
};

TEST_F(LogForwarderLoggingSinkTest, IgnoresLinesLoggedByTheSink) {
  Log("line");
  Flush();
  EXPECT_THAT(entries_, ElementsAre(TextIs("line")));
}

}  // namespace
}  // namespace cobalt
