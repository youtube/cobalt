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

#include "starboard/benchmark/player/endurance_result.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "starboard/configuration_constants.h"
#include "starboard/system.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

using ::testing::ElementsAre;

// Returns a path in the temporary directory that no other process uses.
std::string TempFilePath(const std::string& name) {
  std::vector<char> directory(kSbFileMaxPath + 1);
  EXPECT_TRUE(SbSystemGetPath(kSbSystemPathTempDirectory, directory.data(),
                              directory.size()));
  return std::string(directory.data()) + kSbFileSepChar + "endurance_" +
         std::to_string(getpid()) + "_" + name;
}

// Removes the file when the test ends, also when it ends early.
class ScopedFileRemover {
 public:
  explicit ScopedFileRemover(const std::string& path) : path_(path) {}
  ~ScopedFileRemover() { std::remove(path_.c_str()); }

 private:
  const std::string path_;
};

std::vector<std::string> ReadLines(const std::string& path) {
  std::vector<std::string> lines;
  std::ifstream file(path);
  for (std::string line; std::getline(file, line);) {
    lines.push_back(line);
  }
  return lines;
}

// Splits a CSV line into its fields, honoring double quotes.
std::vector<std::string> SplitCsvLine(const std::string& line) {
  std::vector<std::string> fields(1);
  bool quoted = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quoted && c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
      fields.back() += '"';
      ++i;
    } else if (c == '"') {
      quoted = !quoted;
    } else if (c == ',' && !quoted) {
      fields.emplace_back();
    } else {
      fields.back() += c;
    }
  }
  return fields;
}

// Returns the field of the row of |result| in the column |name|.
std::string Field(const IterationResult& result, const std::string& name) {
  const std::vector<std::string> names = SplitCsvLine(FormatCsvHeader());
  const std::vector<std::string> fields = SplitCsvLine(FormatCsvRow(result));
  EXPECT_EQ(names.size(), fields.size());
  const auto it = std::find(names.begin(), names.end(), name);
  if (it == names.end() || names.size() != fields.size()) {
    ADD_FAILURE() << "No column " << name;
    return "";
  }
  return fields[it - names.begin()];
}

TEST(EnduranceResultTest, HeaderListsTheColumnsInOrder) {
  EXPECT_THAT(
      SplitCsvLine(FormatCsvHeader()),
      ElementsAre("iteration", "start_time", "start_epoch_ms", "video",
                  "gap_ms", "create_ms", "create_to_initialized_ms",
                  "create_to_presenting_ms", "destroy_ms", "status",
                  "error_code", "error_message", "startup_wall_ms",
                  "startup_cpu_ms", "rss_kb", "rss_peak_kb", "end_epoch_ms"));
}

TEST(EnduranceResultTest, RowOfSuccessfulIteration) {
  IterationResult result;
  result.iteration = 3;
  result.start_time =
      IterationResult::WallTime(std::chrono::milliseconds(1'700'000'000'123));
  result.end_time =
      IterationResult::WallTime(std::chrono::milliseconds(1'700'000'001'456));
  result.video = "clip.dmp";
  result.gap = std::chrono::microseconds(1'500);
  result.create = std::chrono::microseconds(2'250);
  result.create_to_initialized = std::chrono::milliseconds(40);
  result.create_to_presenting = std::chrono::microseconds(123'456);
  result.destroy = std::chrono::milliseconds(7);
  result.startup_wall = std::chrono::milliseconds(130);
  result.startup_cpu = std::chrono::milliseconds(55);
  result.rss_kb = 150'000;
  result.rss_peak_kb = 160'000;

  EXPECT_EQ(Field(result, "iteration"), "3");
  EXPECT_EQ(Field(result, "start_epoch_ms"), "1700000000123");
  EXPECT_EQ(Field(result, "end_epoch_ms"), "1700000001456");
  EXPECT_EQ(Field(result, "video"), "clip.dmp");
  EXPECT_EQ(Field(result, "gap_ms"), "1.500");
  EXPECT_EQ(Field(result, "create_ms"), "2.250");
  EXPECT_EQ(Field(result, "create_to_initialized_ms"), "40.000");
  EXPECT_EQ(Field(result, "create_to_presenting_ms"), "123.456");
  EXPECT_EQ(Field(result, "destroy_ms"), "7.000");
  EXPECT_EQ(Field(result, "status"), "ok");
  EXPECT_EQ(Field(result, "error_code"), "");
  EXPECT_EQ(Field(result, "error_message"), "");
  EXPECT_EQ(Field(result, "startup_wall_ms"), "130.000");
  EXPECT_EQ(Field(result, "startup_cpu_ms"), "55.000");
  EXPECT_EQ(Field(result, "rss_kb"), "150000");
  EXPECT_EQ(Field(result, "rss_peak_kb"), "160000");
}

TEST(EnduranceResultTest, StartTimeIsLocalTimeWithMilliseconds) {
  IterationResult result;
  result.start_time =
      IterationResult::WallTime(std::chrono::milliseconds(1'700'000'000'007));

  // The date, the hour and the minute depend on the time zone of the
  // machine; the seconds do not.
  const std::string start_time = Field(result, "start_time");
  ASSERT_EQ(start_time.size(), std::string("2023-11-14 22:13:20.007").size());
  EXPECT_EQ(start_time.substr(start_time.size() - 7), ":20.007");
}

TEST(EnduranceResultTest, UnmeasuredValuesGiveEmptyFields) {
  IterationResult result;
  result.status = kStatusCreateFailed;

  for (const char* name :
       {"gap_ms", "create_ms", "create_to_initialized_ms",
        "create_to_presenting_ms", "destroy_ms", "error_code", "error_message",
        "startup_wall_ms", "startup_cpu_ms", "rss_kb", "rss_peak_kb",
        "end_epoch_ms"}) {
    EXPECT_EQ(Field(result, name), "") << name;
  }
  EXPECT_EQ(Field(result, "status"), "create_failed");
}

TEST(EnduranceResultTest, ErrorMessageIsQuotedAndStaysOneLine) {
  IterationResult result;
  result.status = kStatusPresentingFailed;
  result.error_code = 2;
  result.error_message = "decoder said \"no\", twice\r\nthen stopped";

  const std::string row = FormatCsvRow(result);
  EXPECT_EQ(row.find('\n'), std::string::npos);
  EXPECT_EQ(row.find('\r'), std::string::npos);
  EXPECT_EQ(Field(result, "error_code"), "2");
  EXPECT_EQ(Field(result, "error_message"),
            "decoder said \"no\", twice  then stopped");
  EXPECT_EQ(Field(result, "status"), "presenting_failed");
}

TEST(EnduranceResultTest, VideoIsQuotedOnlyIfNeeded) {
  IterationResult result;
  result.video = "clip.dmp";
  EXPECT_NE(FormatCsvRow(result).find(",clip.dmp,"), std::string::npos);

  result.video = "odd,\"name\".dmp";
  EXPECT_EQ(Field(result, "video"), "odd,\"name\".dmp");
  EXPECT_EQ(Field(result, "status"), "ok");
}

TEST(EnduranceResultTest, ErrorMessageWithoutCodeIsWritten) {
  IterationResult result;
  result.error_message = "no code";

  EXPECT_EQ(Field(result, "error_code"), "");
  EXPECT_EQ(Field(result, "error_message"), "no code");
}

TEST(EnduranceResultTest, EmptyErrorMessageOfAnErrorIsAnEmptyQuotedField) {
  IterationResult result;
  result.error_code = 1;

  EXPECT_NE(FormatCsvRow(result).find(",1,\"\","), std::string::npos);
}

TEST(CsvWriterTest, WritesLinesAndReplacesAnExistingFile) {
  const std::string path = TempFilePath("csv_writer_test.csv");
  const ScopedFileRemover remover(path);
  {
    CsvWriter writer(path);
    ASSERT_TRUE(writer.is_open());
    writer.WriteLine("old");
  }
  {
    CsvWriter writer(path);
    ASSERT_TRUE(writer.is_open());
    writer.WriteLine("first");
    writer.WriteLine("");
    writer.WriteLine("a,\"b\",c");
    // Each line is flushed, so it is in the file while the writer is open.
    EXPECT_THAT(ReadLines(path), ElementsAre("first", "", "a,\"b\",c"));
    EXPECT_FALSE(writer.write_failed());
  }
}

TEST(CsvWriterTest, WritesEmptyStringView) {
  const std::string path = TempFilePath("csv_writer_empty_test.csv");
  const ScopedFileRemover remover(path);
  CsvWriter writer(path);
  ASSERT_TRUE(writer.is_open());

  writer.WriteLine(std::string_view());

  EXPECT_FALSE(writer.write_failed());
  EXPECT_THAT(ReadLines(path), ElementsAre(""));
}

TEST(CsvWriterTest, ReportsFileThatCannotBeOpened) {
  CsvWriter writer(TempFilePath("no_such_directory") + kSbFileSepChar +
                   "results.csv");

  EXPECT_FALSE(writer.is_open());
  EXPECT_FALSE(writer.write_failed());
  writer.WriteLine("lost");
  EXPECT_TRUE(writer.write_failed());
}

TEST(EnduranceResultTest, ResolvesStatus) {
  EXPECT_EQ(ResolveIterationStatus("ok", false, std::nullopt), "ok");
  // A player error makes a successful iteration an error...
  EXPECT_EQ(ResolveIterationStatus("ok", true, std::nullopt), "error");
  // ... but does not hide the step that failed.
  EXPECT_EQ(ResolveIterationStatus("presenting_failed", true, std::nullopt),
            "presenting_failed");
  EXPECT_EQ(ResolveIterationStatus("create_failed", false, std::nullopt),
            "create_failed");
  // A hung step overrides the rest.
  EXPECT_EQ(ResolveIterationStatus("ok", false, "destroy"), "destroy_hung");
  EXPECT_EQ(ResolveIterationStatus("initialize_failed", true, "create"),
            "create_hung");
}

TEST(EnduranceResultTest, StatusNamesAreStable) {
  // Tools that read the CSV file know these names.
  EXPECT_STREQ(kStatusOk, "ok");
  EXPECT_STREQ(kStatusError, "error");
  EXPECT_STREQ(kStatusOutputModeNotSupported, "output_mode_not_supported");
  EXPECT_STREQ(kStatusCreateFailed, "create_failed");
  EXPECT_STREQ(kStatusInitializeFailed, "initialize_failed");
  EXPECT_STREQ(kStatusPresentingFailed, "presenting_failed");
  EXPECT_STREQ(kStatusHungSuffix, "_hung");
}

}  // namespace
}  // namespace starboard
