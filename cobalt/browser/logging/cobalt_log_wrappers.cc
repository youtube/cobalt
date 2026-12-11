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

// Hidden link-time wrappers (-Wl,--wrap=) intercepting Cobalt-side logging and
// stdio writev() calls entirely above the Starboard API boundary. write(),
// SbLogRaw(), and SbLogRawFormat() are intentionally not wrapped because
// async-signal-safe crash handlers call them directly.

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <limits>
#include <string>
#include <string_view>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "cobalt/browser/logging/cobalt_log_collector.h"
#include "starboard/log.h"

namespace cobalt {

struct CobaltLogWrapperAccess {
  using ScopedReentrancyGuard = CobaltLogCollector::ScopedReentrancyGuard;

  static CobaltLogCollector* GetActiveCollector() {
    return CobaltLogCollector::GetActiveGlobalCollector();
  }

  static size_t MaxMessageBytes(const CobaltLogCollector* collector) {
    return collector->config_.max_message_bytes;
  }

  static void RecordSbLog(CobaltLogCollector* collector,
                          CobaltLogCollector::LogSeverity fallback_severity,
                          std::string_view raw_message) {
    collector->RecordWrappedSbLog(fallback_severity, raw_message);
  }

  static void RecordStdio(CobaltLogCollector* collector,
                          std::string_view data) {
    collector->RecordWrappedStdio(data);
  }
};

namespace {

// Upper bound on temporary heap assembly for scatter-gather writev() calls so
// buffered multi-line stdout flushes stay intact without unbounded allocation.
constexpr size_t kMaxWritevAssemblyBytes = 16 * 1024;

// Extra headroom when sizing SbLogFormat() capture buffers so a leading log
// header stripped by ParseFormattedLogHeader() does not prematurely shorten a
// message near max_message_bytes.
constexpr size_t kFormatHeaderHeadroomBytes = 256;

CobaltLogCollector::LogSeverity SeverityFromStarboardLogPriority(
    SbLogPriority priority) {
  switch (priority) {
    case kSbLogPriorityWarning:
      return CobaltLogCollector::LogSeverity::kWarning;
    case kSbLogPriorityError:
      return CobaltLogCollector::LogSeverity::kError;
    case kSbLogPriorityFatal:
      return CobaltLogCollector::LogSeverity::kFatal;
    case kSbLogPriorityInfo:
    case kSbLogPriorityUnknown:
    default:
      return CobaltLogCollector::LogSeverity::kInfo;
  }
}

size_t ComputeFormatCaptureLimit(size_t max_message_bytes) {
  constexpr size_t kMaxSize = std::numeric_limits<size_t>::max();
  if (max_message_bytes > kMaxSize - kFormatHeaderHeadroomBytes) {
    return kMaxSize;
  }
  return max_message_bytes + kFormatHeaderHeadroomBytes;
}

void RecordIovec(CobaltLogCollector* collector,
                 base::span<const struct iovec> iov,
                 size_t written) {
  std::string_view single_chunk;
  size_t non_empty_chunks = 0;
  size_t remaining = written;

  for (const struct iovec& vec : iov) {
    if (remaining == 0) {
      break;
    }
    if (!vec.iov_base || vec.iov_len == 0) {
      continue;
    }
    const size_t chunk_len = std::min(vec.iov_len, remaining);
    remaining -= chunk_len;
    if (non_empty_chunks == 0) {
      single_chunk =
          std::string_view(static_cast<const char*>(vec.iov_base), chunk_len);
    }
    ++non_empty_chunks;
    if (non_empty_chunks > 1) {
      break;
    }
  }

  if (non_empty_chunks == 0) {
    return;
  }
  if (non_empty_chunks == 1) {
    CobaltLogWrapperAccess::RecordStdio(collector, single_chunk);
    return;
  }

  const size_t max_msg = CobaltLogWrapperAccess::MaxMessageBytes(collector);
  const size_t min_trunc_cap =
      max_msg < std::numeric_limits<size_t>::max() ? max_msg + 1 : max_msg;
  const size_t assembly_cap =
      std::min(written, std::max(min_trunc_cap, kMaxWritevAssemblyBytes));

  std::string assembled;
  assembled.reserve(assembly_cap);
  remaining = assembly_cap;
  for (const struct iovec& vec : iov) {
    if (remaining == 0) {
      break;
    }
    if (!vec.iov_base || vec.iov_len == 0) {
      continue;
    }
    const size_t chunk_len = std::min(vec.iov_len, remaining);
    assembled.append(static_cast<const char*>(vec.iov_base), chunk_len);
    remaining -= chunk_len;
  }

  CobaltLogWrapperAccess::RecordStdio(collector, assembled);
}

}  // namespace
}  // namespace cobalt

extern "C" {

void __real_SbLog(SbLogPriority priority, const char* message);
void __real_SbLogFormat(const char* format, va_list args);
ssize_t __real_writev(int fd, const struct iovec* iov, int iovcnt);

__attribute__((visibility("hidden"))) void __wrap_SbLog(SbLogPriority priority,
                                                        const char* message) {
  cobalt::CobaltLogCollector* collector =
      cobalt::CobaltLogWrapperAccess::GetActiveCollector();
  if (!collector || !message) {
    __real_SbLog(priority, message);
    return;
  }

  cobalt::CobaltLogWrapperAccess::ScopedReentrancyGuard guard;
  if (guard.entered()) {
    const int saved_errno = errno;
    cobalt::CobaltLogWrapperAccess::RecordSbLog(
        collector, cobalt::SeverityFromStarboardLogPriority(priority), message);
    errno = saved_errno;
  }
  __real_SbLog(priority, message);
}

__attribute__((visibility("hidden"))) SB_PRINTF_FORMAT(
    1,
    0) void __wrap_SbLogFormat(const char* format, va_list args) {
  cobalt::CobaltLogCollector* collector =
      cobalt::CobaltLogWrapperAccess::GetActiveCollector();
  if (!collector || !format) {
    __real_SbLogFormat(format, args);
    return;
  }

  cobalt::CobaltLogWrapperAccess::ScopedReentrancyGuard guard;
  if (guard.entered()) {
    const int saved_errno = errno;
    const size_t max_capture = cobalt::ComputeFormatCaptureLimit(
        cobalt::CobaltLogWrapperAccess::MaxMessageBytes(collector));
    char stack_buf[512];
    va_list copy;
    va_copy(copy, args);
    const int needed = vsnprintf(stack_buf, sizeof(stack_buf), format, copy);
    va_end(copy);

    if (needed > 0) {
      const size_t needed_size = static_cast<size_t>(needed);
      if (needed_size < sizeof(stack_buf) ||
          sizeof(stack_buf) - 1 >= max_capture) {
        cobalt::CobaltLogWrapperAccess::RecordSbLog(
            collector, cobalt::CobaltLogCollector::LogSeverity::kInfo,
            std::string_view(stack_buf,
                             std::min(needed_size, sizeof(stack_buf) - 1)));
      } else {
        const size_t capture_len = std::min(needed_size, max_capture);
        std::string heap_buf(capture_len + 1, '\0');
        va_list copy2;
        va_copy(copy2, args);
        const int formatted =
            vsnprintf(heap_buf.data(), heap_buf.size(), format, copy2);
        va_end(copy2);
        if (formatted > 0) {
          cobalt::CobaltLogWrapperAccess::RecordSbLog(
              collector, cobalt::CobaltLogCollector::LogSeverity::kInfo,
              std::string_view(
                  heap_buf.data(),
                  std::min(static_cast<size_t>(formatted), capture_len)));
        }
      }
    }
    errno = saved_errno;
  }
  __real_SbLogFormat(format, args);
}

__attribute__((visibility("hidden"))) ssize_t
__wrap_writev(int fd, const struct iovec* iov, int iovcnt) {
  if (fd != STDOUT_FILENO && fd != STDERR_FILENO) {
    return __real_writev(fd, iov, iovcnt);
  }
  cobalt::CobaltLogCollector* collector =
      cobalt::CobaltLogWrapperAccess::GetActiveCollector();
  if (!collector || !iov || iovcnt <= 0) {
    return __real_writev(fd, iov, iovcnt);
  }

  cobalt::CobaltLogWrapperAccess::ScopedReentrancyGuard guard;
  const ssize_t written = __real_writev(fd, iov, iovcnt);
  if (written > 0 && guard.entered()) {
    const int saved_errno = errno;
    const auto iov_span = UNSAFE_TODO(
        base::span<const struct iovec>(iov, static_cast<size_t>(iovcnt)));
    cobalt::RecordIovec(collector, iov_span, static_cast<size_t>(written));
    errno = saved_errno;
  }
  return written;
}

}  // extern "C"
