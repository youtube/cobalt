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

#include <errno.h>
#include <stdio.h>
#include <sys/uio.h>
#include <unistd.h>

#include <string>

#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/test/bind.h"
#include "cobalt/browser/logging/buildflags.h"
#include "cobalt/browser/logging/cobalt_log_collector.h"
#include "starboard/log.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace {

using LogSeverity = CobaltLogCollector::LogSeverity;

// Verifies that enabling the process-wide linker wrappers captures Chromium
// LOG(), direct SbLog() (including Starboard-formatted headers), and
// SbLogFormatF() calls exactly once without duplicating nested stdio writes
// inside SbLog, and leaves logging uncaptured when hooks are disabled or idle.
TEST(CobaltLogCollectorTest, LinkerWrappersCaptureSbLogAndBaseLoggingOnce) {
  CobaltLogCollector* collector = CobaltLogCollector::GetInstance();
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting(
      [collector]() { collector->UninstallHooksForTesting(); }));

  collector->UninstallHooksForTesting();

  constexpr char kDisabledSentinel[] = "cobalt-wrap-hooks-disabled-sentinel";
  constexpr char kIdleSentinel[] = "cobalt-wrap-idle-sentinel";
  constexpr char kBaseLogSentinel[] = "cobalt-wrap-base-log-warning-sentinel";
  constexpr char kSbFormattedSentinel[] = "cobalt-wrap-sb-formatted-sentinel";
  constexpr char kSbPlainSentinel[] = "cobalt-wrap-sb-plain-sentinel";
  constexpr char kSbFormatFSentinel[] = "cobalt-wrap-sblogformatf-sentinel";

  // With hooks uninstalled, even an active consumer must not capture wrapper
  // traffic.
  {
    CobaltLogCollector::ScopedConsumer consumer = collector->RegisterConsumer();
    const uint64_t seq = collector->SnapshotStats().latest_seq;
    SbLog(kSbLogPriorityInfo, kDisabledSentinel);
    CobaltLogCollector::ReadResult res =
        collector->ReadSince(seq, /*max_entries=*/50, /*max_bytes=*/64 * 1024);
    for (const CobaltLogCollector::LogEntry& entry : res.entries) {
      EXPECT_EQ(entry.message.find(kDisabledSentinel), std::string::npos);
    }
  }

  collector->InstallHooks();
  // Repeated InstallHooks() calls are idempotent.
  collector->InstallHooks();

  // With no consumer registered, wrapper traffic stays completely idle.
  const uint64_t idle_seq = collector->SnapshotStats().latest_seq;
  SbLog(kSbLogPriorityInfo, kIdleSentinel);
  EXPECT_EQ(collector->SnapshotStats().buffered_entries, 0u);
  EXPECT_EQ(collector->SnapshotStats().latest_seq, idle_seq);

  {
    CobaltLogCollector::ScopedConsumer consumer = collector->RegisterConsumer();
    const uint64_t start_seq = collector->SnapshotStats().latest_seq;

    LOG(WARNING) << kBaseLogSentinel;

    errno = EACCES;
    SbLog(kSbLogPriorityError,
          "[worker/7:1207/235012.123456(UTC):ERROR:media_sink.cc(88)] "
          "cobalt-wrap-sb-formatted-sentinel\n");
    EXPECT_EQ(errno, EACCES);

    SbLog(kSbLogPriorityInfo, "cobalt-wrap-sb-plain-sentinel\n");

    const std::string long_arg(600, 'q');
    errno = ENOSPC;
    SbLogFormatF("%s-%s\n", kSbFormatFSentinel, long_arg.c_str());
    EXPECT_EQ(errno, ENOSPC);

    CobaltLogCollector::ReadResult result = collector->ReadSince(
        start_seq, /*max_entries=*/200, /*max_bytes=*/256 * 1024);

    int base_log_matches = 0;
    int sb_formatted_matches = 0;
    int sb_plain_matches = 0;
    int sb_formatf_matches = 0;
    for (const CobaltLogCollector::LogEntry& entry : result.entries) {
      if (entry.message.find(kBaseLogSentinel) != std::string::npos) {
        ++base_log_matches;
        EXPECT_EQ(entry.message, kBaseLogSentinel);
        EXPECT_EQ(entry.severity, LogSeverity::kWarning);
        EXPECT_EQ(entry.file, "cobalt_log_wrappers_unittest.cc");
        EXPECT_GT(entry.line, 0);
      }
      if (entry.message.find(kSbFormattedSentinel) != std::string::npos) {
        ++sb_formatted_matches;
        EXPECT_EQ(entry.message, kSbFormattedSentinel);
        EXPECT_EQ(entry.severity, LogSeverity::kError);
        EXPECT_EQ(entry.file, "media_sink.cc");
        EXPECT_EQ(entry.line, 88);
      }
      if (entry.message.find(kSbPlainSentinel) != std::string::npos) {
        ++sb_plain_matches;
        EXPECT_EQ(entry.message, kSbPlainSentinel);
        EXPECT_EQ(entry.severity, LogSeverity::kInfo);
        EXPECT_TRUE(entry.file.empty());
        EXPECT_EQ(entry.line, 0);
      }
      if (entry.message.find(kSbFormatFSentinel) != std::string::npos) {
        ++sb_formatf_matches;
        EXPECT_EQ(entry.message,
                  std::string(kSbFormatFSentinel) + "-" + long_arg);
        EXPECT_EQ(entry.severity, LogSeverity::kInfo);
      }
    }

    // Exactly 1 match each proves the reentrancy guard prevents double-capture
    // when __real_SbLog / __real_SbLogFormat writes to stderr in-process.
    EXPECT_EQ(base_log_matches, 1);
    EXPECT_EQ(sb_formatted_matches, 1);
    EXPECT_EQ(sb_plain_matches, 1);
    EXPECT_EQ(sb_formatf_matches, 1);
  }
}

// Verifies that the writev() wrapper captures stdout/stderr output (splitting
// multi-line chunks, assembling scatter-gather iovecs, and on hermetic musl
// builds capturing fprintf), ignores non-stdio file descriptors such as pipes,
// preserves errno on both success and failure, and leaves async-signal-safe
// write() unwrapped.
TEST(CobaltLogCollectorTest, LinkerWrappersCaptureStdioAndPreserveErrno) {
  CobaltLogCollector* collector = CobaltLogCollector::GetInstance();
  base::ScopedClosureRunner cleanup(base::BindLambdaForTesting(
      [collector]() { collector->UninstallHooksForTesting(); }));

  collector->InstallHooks();
  CobaltLogCollector::ScopedConsumer consumer = collector->RegisterConsumer();
  const uint64_t start_seq = collector->SnapshotStats().latest_seq;

  // Single-chunk writev() with multiple newline-delimited lines splits into
  // separate entries and preserves errno.
  constexpr char kWritevLine1[] = "cobalt-wrap-writev-line1";
  constexpr char kWritevLine2[] = "cobalt-wrap-writev-line2";
  const std::string multi_line =
      std::string(kWritevLine1) + "\n" + kWritevLine2 + "\r\n";
  struct iovec multi_iov = {const_cast<char*>(multi_line.data()),
                            multi_line.size()};
  errno = EAGAIN;
  ASSERT_EQ(writev(STDERR_FILENO, &multi_iov, 1),
            static_cast<ssize_t>(multi_line.size()));
  EXPECT_EQ(errno, EAGAIN);

  // Scatter-gather writev() combining an empty iovec with two non-empty chunks
  // into one coherent line.
  constexpr char kIovPart1[] = "cobalt-wrap-writev-";
  constexpr char kIovPart2[] = "combined-line\n";
  struct iovec iov[3] = {
      {nullptr, 0},
      {const_cast<char*>(kIovPart1), sizeof(kIovPart1) - 1},
      {const_cast<char*>(kIovPart2), sizeof(kIovPart2) - 1},
  };
  const ssize_t expected_iov_len =
      static_cast<ssize_t>((sizeof(kIovPart1) - 1) + (sizeof(kIovPart2) - 1));
  errno = EBUSY;
  ASSERT_EQ(writev(STDERR_FILENO, iov, 3), expected_iov_len);
  EXPECT_EQ(errno, EBUSY);

  // Failing writev() on an invalid descriptor (using positive iovcnt to avoid
  // UB in Starboard's __abi_wrap_writev VLA) must propagate -1 and EBADF.
  errno = 0;
  EXPECT_EQ(writev(/*fd=*/-1, &multi_iov, 1), -1);
  EXPECT_EQ(errno, EBADF);

  // Raw write() to stderr must remain unwrapped so async-signal-safe crash
  // handlers never enter the collector.
  constexpr char kRawWriteSentinel[] = "cobalt-raw-write-unwrapped\n";
  ASSERT_EQ(
      write(STDERR_FILENO, kRawWriteSentinel, sizeof(kRawWriteSentinel) - 1),
      static_cast<ssize_t>(sizeof(kRawWriteSentinel) - 1));

  // Non-stdio file descriptors (e.g. a pipe) must bypass capture completely.
  int pipe_fds[2] = {-1, -1};
  ASSERT_EQ(pipe(pipe_fds), 0);
  base::ScopedClosureRunner close_pipe(base::BindLambdaForTesting([&]() {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
  }));
  constexpr char kPipeSentinel[] = "cobalt-wrap-pipe-must-not-capture\n";
  struct iovec pipe_iov = {const_cast<char*>(kPipeSentinel),
                           sizeof(kPipeSentinel) - 1};
  ASSERT_EQ(writev(pipe_fds[1], &pipe_iov, 1),
            static_cast<ssize_t>(sizeof(kPipeSentinel) - 1));

#if BUILDFLAG(COBALT_LOG_COLLECTOR_HERMETIC_LIBC)
  constexpr char kFprintfSentinel[] = "cobalt-wrap-musl-fprintf-sentinel";
  fprintf(stderr, "%s\n", kFprintfSentinel);
  fflush(stderr);
#endif

  CobaltLogCollector::ReadResult result = collector->ReadSince(
      start_seq, /*max_entries=*/200, /*max_bytes=*/256 * 1024);

  int line1_matches = 0;
  int line2_matches = 0;
  int writev_matches = 0;
  int raw_write_matches = 0;
  int pipe_matches = 0;
#if BUILDFLAG(COBALT_LOG_COLLECTOR_HERMETIC_LIBC)
  int fprintf_matches = 0;
#endif
  for (const CobaltLogCollector::LogEntry& entry : result.entries) {
    if (entry.message == kWritevLine1) {
      ++line1_matches;
      EXPECT_EQ(entry.severity, LogSeverity::kInfo);
      EXPECT_TRUE(entry.file.empty());
      EXPECT_EQ(entry.line, 0);
    }
    if (entry.message == kWritevLine2) {
      ++line2_matches;
      EXPECT_EQ(entry.severity, LogSeverity::kInfo);
    }
    if (entry.message == "cobalt-wrap-writev-combined-line") {
      ++writev_matches;
      EXPECT_EQ(entry.severity, LogSeverity::kInfo);
    }
    if (entry.message.find("cobalt-raw-write-unwrapped") != std::string::npos) {
      ++raw_write_matches;
    }
    if (entry.message.find("cobalt-wrap-pipe-must-not-capture") !=
        std::string::npos) {
      ++pipe_matches;
    }
#if BUILDFLAG(COBALT_LOG_COLLECTOR_HERMETIC_LIBC)
    if (entry.message == kFprintfSentinel) {
      ++fprintf_matches;
      EXPECT_EQ(entry.severity, LogSeverity::kInfo);
    }
#endif
  }

  EXPECT_EQ(line1_matches, 1);
  EXPECT_EQ(line2_matches, 1);
  EXPECT_EQ(writev_matches, 1);
  EXPECT_EQ(raw_write_matches, 0);
  EXPECT_EQ(pipe_matches, 0);
#if BUILDFLAG(COBALT_LOG_COLLECTOR_HERMETIC_LIBC)
  EXPECT_EQ(fprintf_matches, 1);
#endif
}

}  // namespace
}  // namespace cobalt
