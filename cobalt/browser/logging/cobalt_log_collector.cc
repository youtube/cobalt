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

#include "cobalt/browser/logging/cobalt_log_collector.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "base/auto_reset.h"
#include "base/check_op.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/threading/thread_id_name_manager.h"

namespace cobalt {
namespace {

// Guards against recursive capture from inside the collector or from stdio
// writes executed by forwarded __real_SbLog* calls on the same thread.
thread_local bool g_in_cobalt_log_collector = false;

bool IsAllAsciiDigits(std::string_view text) {
  if (text.empty()) {
    return false;
  }
  for (char c : text) {
    if (!base::IsAsciiDigit(c)) {
      return false;
    }
  }
  return true;
}

std::optional<CobaltLogCollector::LogSeverity> ParseSeverityToken(
    std::string_view token,
    CobaltLogCollector::LogSeverity fallback_severity) {
  if (token == "INFO") {
    return CobaltLogCollector::LogSeverity::kInfo;
  }
  if (token == "WARNING") {
    return CobaltLogCollector::LogSeverity::kWarning;
  }
  if (token == "ERROR") {
    return CobaltLogCollector::LogSeverity::kError;
  }
  if (token == "FATAL") {
    return CobaltLogCollector::LogSeverity::kFatal;
  }
  if (token == "UNKNOWN") {
    return fallback_severity;
  }
  constexpr std::string_view kVerbosePrefix = "VERBOSE";
  if (token.starts_with(kVerbosePrefix) &&
      IsAllAsciiDigits(token.substr(kVerbosePrefix.size()))) {
    return CobaltLogCollector::LogSeverity::kVerbose;
  }
  return std::nullopt;
}

std::string ExtractBasename(std::string_view path) {
  if (path.empty()) {
    return std::string();
  }
  size_t last_sep = path.find_last_of("/\\");
  if (last_sep != std::string_view::npos) {
    path.remove_prefix(last_sep + 1);
  }
  return std::string(path);
}

std::string_view StripTrailingNewlines(std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.remove_suffix(1);
  }
  return text;
}

// Truncates |text| to at most |max_bytes| while keeping the resulting UTF-8
// prefix well-formed by trimming any incomplete trailing multi-byte sequence.
std::string TruncateUtf8(std::string_view text,
                         size_t max_bytes,
                         bool* truncated) {
  if (text.size() <= max_bytes) {
    *truncated = false;
    return std::string(text);
  }
  *truncated = true;
  if (max_bytes == 0) {
    return std::string();
  }
  return std::string(base::TruncateUTF8ToByteSize(text, max_bytes));
}

size_t EstimateEntryBytes(const CobaltLogCollector::LogEntry& entry) {
  return sizeof(CobaltLogCollector::LogEntry) + entry.file.size() +
         entry.thread_name.size() + entry.message.size();
}

}  // namespace

std::atomic<CobaltLogCollector*> CobaltLogCollector::active_global_collector_{
    nullptr};

CobaltLogCollector::ScopedReentrancyGuard::ScopedReentrancyGuard() {
  if (!g_in_cobalt_log_collector) {
    g_in_cobalt_log_collector = true;
    entered_ = true;
  }
}

CobaltLogCollector::ScopedReentrancyGuard::~ScopedReentrancyGuard() {
  if (entered_) {
    g_in_cobalt_log_collector = false;
  }
}

CobaltLogCollector::ScopedConsumer::ScopedConsumer(
    CobaltLogCollector* collector)
    : collector_(collector) {}

CobaltLogCollector::ScopedConsumer::ScopedConsumer(
    ScopedConsumer&& other) noexcept
    : collector_(std::exchange(other.collector_, nullptr)) {}

CobaltLogCollector::ScopedConsumer&
CobaltLogCollector::ScopedConsumer::operator=(ScopedConsumer&& other) noexcept {
  if (this != &other) {
    Reset();
    collector_ = std::exchange(other.collector_, nullptr);
  }
  return *this;
}

CobaltLogCollector::ScopedConsumer::~ScopedConsumer() {
  Reset();
}

void CobaltLogCollector::ScopedConsumer::Reset() {
  if (collector_) {
    CobaltLogCollector* collector = std::exchange(collector_, nullptr);
    collector->UnregisterConsumer();
  }
}

// static
CobaltLogCollector* CobaltLogCollector::GetInstance() {
  static base::NoDestructor<CobaltLogCollector> instance;
  return instance.get();
}

// static
CobaltLogCollector::ParsedLogLine CobaltLogCollector::ParseFormattedLogHeader(
    std::string_view raw,
    LogSeverity fallback_severity) {
  ParsedLogLine fallback;
  fallback.severity = fallback_severity;
  fallback.message = raw;

  if (raw.empty() || raw.front() != '[') {
    return fallback;
  }

  const size_t line_end = raw.find('\n');
  const std::string_view first_line =
      line_end == std::string_view::npos ? raw : raw.substr(0, line_end);
  const size_t close_pos = first_line.find("] ");
  if (close_pos == std::string_view::npos || close_pos <= 1) {
    return fallback;
  }

  const std::string_view header = first_line.substr(1, close_pos - 1);
  std::string_view file;
  std::string_view line_str;
  size_t before_file_colon = std::string_view::npos;

  if (header.back() == ')') {
    // Starboard format: `[...:PRIORITY:filename(line)] message`.
    const size_t open_paren = header.rfind('(');
    if (open_paren == std::string_view::npos || open_paren == 0) {
      return fallback;
    }
    line_str = header.substr(open_paren + 1, header.size() - open_paren - 2);
    before_file_colon = header.rfind(':', open_paren - 1);
    if (before_file_colon == std::string_view::npos) {
      return fallback;
    }
    file = header.substr(before_file_colon + 1,
                         open_paren - before_file_colon - 1);
  } else {
    // Chromium format: `[...:SEVERITY:filename:line] message`.
    const size_t last_colon = header.rfind(':');
    if (last_colon == std::string_view::npos || last_colon == 0) {
      return fallback;
    }
    line_str = header.substr(last_colon + 1);
    before_file_colon = header.rfind(':', last_colon - 1);
    if (before_file_colon == std::string_view::npos) {
      return fallback;
    }
    file = header.substr(before_file_colon + 1,
                         last_colon - before_file_colon - 1);
  }

  if (file.empty() || file.find_first_of(" \t\r\n") != std::string_view::npos ||
      !IsAllAsciiDigits(line_str)) {
    return fallback;
  }

  int parsed_line = 0;
  if (!base::StringToInt(line_str, &parsed_line) || parsed_line < 0) {
    return fallback;
  }

  const size_t sev_colon = before_file_colon > 0
                               ? header.rfind(':', before_file_colon - 1)
                               : std::string_view::npos;
  const size_t sev_start =
      sev_colon == std::string_view::npos ? 0 : sev_colon + 1;
  const std::string_view severity_token =
      header.substr(sev_start, before_file_colon - sev_start);
  std::optional<LogSeverity> parsed_severity =
      ParseSeverityToken(severity_token, fallback_severity);
  if (!parsed_severity.has_value()) {
    return fallback;
  }

  ParsedLogLine parsed;
  parsed.severity = *parsed_severity;
  parsed.file = file;
  parsed.line = parsed_line;
  parsed.message = raw.substr(close_pos + 2);
  return parsed;
}

CobaltLogCollector::CobaltLogCollector() : CobaltLogCollector(Config()) {}

CobaltLogCollector::CobaltLogCollector(Config config)
    : config_(config), notify_state_(base::MakeRefCounted<NotifyState>()) {
  base::AutoLock notify_lock(notify_state_->lock);
  notify_state_->collector = this;
}

CobaltLogCollector::~CobaltLogCollector() {
  base::AutoLock notify_lock(notify_state_->lock);
  notify_state_->collector = nullptr;
}

void CobaltLogCollector::InstallHooks() {
  DCHECK_EQ(this, GetInstance());
  base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
  base::AutoLock lock(lock_);
  if (hooks_installed_.load(std::memory_order_relaxed)) {
    return;
  }
  hooks_installed_.store(true, std::memory_order_release);
  if (active_consumers_.load(std::memory_order_relaxed) > 0) {
    active_global_collector_.store(this, std::memory_order_release);
  }
}

void CobaltLogCollector::UninstallHooksForTesting() {
  DCHECK_EQ(this, GetInstance());
  base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
  base::AutoLock lock(lock_);
  if (!hooks_installed_.load(std::memory_order_relaxed)) {
    return;
  }
  hooks_installed_.store(false, std::memory_order_release);
  active_global_collector_.store(nullptr, std::memory_order_release);
}

CobaltLogCollector::ScopedConsumer CobaltLogCollector::RegisterConsumer() {
  base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
  base::AutoLock lock(lock_);
  active_consumers_.fetch_add(1, std::memory_order_acq_rel);
  if (hooks_installed_.load(std::memory_order_relaxed)) {
    active_global_collector_.store(this, std::memory_order_release);
  }
  return ScopedConsumer(this);
}

void CobaltLogCollector::UnregisterConsumer() {
  std::deque<LogEntry> entries_to_free;
  {
    base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
    base::AutoLock lock(lock_);
    uint32_t previous =
        active_consumers_.fetch_sub(1, std::memory_order_acq_rel);
    DCHECK_GT(previous, 0u);
    if (previous <= 1) {
      if (hooks_installed_.load(std::memory_order_relaxed)) {
        active_global_collector_.store(nullptr, std::memory_order_release);
      }
      // Release ring memory immediately once the last consumer stops, freeing
      // the swapped storage outside lock_.
      entries_to_free.swap(entries_);
      buffered_bytes_ = 0;
      notify_pending_ = false;
      ++notify_generation_;
    }
  }
}

void CobaltLogCollector::SetNotifyCallback(
    scoped_refptr<base::SequencedTaskRunner> task_runner,
    base::RepeatingClosure callback) {
  scoped_refptr<base::SequencedTaskRunner> old_task_runner;
  base::RepeatingClosure old_callback;
  {
    base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
    base::AutoLock lock(lock_);
    ++notify_generation_;
    old_task_runner = std::move(notify_task_runner_);
    old_callback = std::move(notify_callback_);
    notify_pending_ = false;
    if (task_runner && callback) {
      notify_task_runner_ = std::move(task_runner);
      notify_callback_ = std::move(callback);
    }
  }
}

void CobaltLogCollector::RecordLogMessage(LogSeverity severity,
                                          const char* file,
                                          int line,
                                          std::string_view message) {
  if (active_consumers_.load(std::memory_order_relaxed) == 0) {
    return;
  }
  ScopedReentrancyGuard guard;
  if (!guard.entered()) {
    return;
  }
  RecordLogMessageInternal(severity,
                           file ? std::string_view(file) : std::string_view(),
                           line, message, /*require_hooks_installed=*/false);
}

void CobaltLogCollector::RecordWrappedSbLog(LogSeverity fallback_severity,
                                            std::string_view raw_message) {
  ParsedLogLine parsed =
      ParseFormattedLogHeader(raw_message, fallback_severity);
  RecordLogMessageInternal(parsed.severity, parsed.file, parsed.line,
                           parsed.message, /*require_hooks_installed=*/true);
}

void CobaltLogCollector::RecordWrappedStdio(std::string_view data) {
  size_t pos = 0;
  while (pos < data.size()) {
    const size_t newline = data.find('\n', pos);
    std::string_view line = newline == std::string_view::npos
                                ? data.substr(pos)
                                : data.substr(pos, newline - pos);
    line = StripTrailingNewlines(line);
    if (!line.empty()) {
      RecordLogMessageInternal(LogSeverity::kInfo, std::string_view(), 0, line,
                               /*require_hooks_installed=*/true);
    }
    if (newline == std::string_view::npos) {
      break;
    }
    pos = newline + 1;
  }
}

void CobaltLogCollector::RecordLogMessageInternal(
    LogSeverity severity,
    std::string_view file,
    int line,
    std::string_view message,
    bool require_hooks_installed) {
  LogEntry entry;
  entry.timestamp_ms = base::Time::Now().InMillisecondsFSinceUnixEpoch();
  entry.severity = severity;
  entry.file = ExtractBasename(file);
  entry.line = line;
  const char* thread_name =
      base::ThreadIdNameManager::GetInstance()->GetNameForCurrentThread();
  std::string_view thread_view =
      thread_name ? std::string_view(thread_name) : std::string_view();
  if (!thread_view.empty()) {
    entry.thread_name = std::string(thread_view);
  }
  entry.message =
      TruncateUtf8(StripTrailingNewlines(message), config_.max_message_bytes,
                   &entry.message_truncated);
  const size_t entry_bytes = EstimateEntryBytes(entry);

  scoped_refptr<base::SequencedTaskRunner> task_runner_to_notify;
  uint64_t notify_generation = 0;
  {
    base::AutoLock lock(lock_);
    // Re-check under lock so entries are never retained in the ring buffer
    // after the final consumer unregisters or hooks are disabled.
    if (active_consumers_.load(std::memory_order_relaxed) == 0 ||
        (require_hooks_installed &&
         !hooks_installed_.load(std::memory_order_relaxed)) ||
        config_.max_entries == 0 || config_.max_bytes == 0) {
      return;
    }

    entry.seq = next_seq_++;
    while (!entries_.empty() &&
           (entries_.size() >= config_.max_entries ||
            entry_bytes > config_.max_bytes ||
            buffered_bytes_ > config_.max_bytes - entry_bytes)) {
      buffered_bytes_ -= EstimateEntryBytes(entries_.front());
      entries_.pop_front();
      ++dropped_count_;
    }

    entries_.push_back(std::move(entry));
    buffered_bytes_ += entry_bytes;

    if (!notify_pending_ && notify_task_runner_ && notify_callback_) {
      notify_pending_ = true;
      notify_generation = notify_generation_;
      task_runner_to_notify = notify_task_runner_;
    }
  }

  if (task_runner_to_notify) {
    task_runner_to_notify->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&CobaltLogCollector::DispatchNotification, notify_state_,
                       notify_generation),
        config_.notify_delay);
  }
}

CobaltLogCollector::ReadResult CobaltLogCollector::ReadSince(
    uint64_t after_seq,
    size_t max_entries,
    size_t max_bytes,
    LogSeverity min_severity) const {
  ReadResult result;
  base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
  base::AutoLock lock(lock_);
  result.dropped_count = dropped_count_;
  result.next_seq = after_seq;

  if (entries_.empty()) {
    const uint64_t latest_seq = next_seq_ > 1 ? next_seq_ - 1 : 0;
    result.next_seq = std::max(after_seq, latest_seq);
    return result;
  }

  if (after_seq >= entries_.back().seq) {
    result.next_seq = after_seq;
    return result;
  }

  // Entries in the ring have strictly contiguous sequence numbers starting at
  // entries_.front().seq, so jump directly to the first unread entry in O(1).
  const uint64_t first_seq = entries_.front().seq;
  const size_t start_index =
      after_seq < first_seq ? 0
                            : static_cast<size_t>(after_seq - first_seq + 1);
  DCHECK_LT(start_index, entries_.size());
  DCHECK_EQ(entries_[start_index].seq,
            after_seq < first_seq ? first_seq : after_seq + 1);

  size_t accumulated_bytes = 0;
  for (size_t i = start_index; i < entries_.size(); ++i) {
    const LogEntry& entry = entries_[i];
    if (static_cast<int>(entry.severity) < static_cast<int>(min_severity)) {
      result.next_seq = entry.seq;
      continue;
    }
    const size_t entry_bytes = EstimateEntryBytes(entry);
    if ((max_entries > 0 && result.entries.size() >= max_entries) ||
        (max_bytes > 0 && !result.entries.empty() &&
         (entry_bytes > max_bytes ||
          accumulated_bytes > max_bytes - entry_bytes))) {
      result.truncated = true;
      break;
    }
    result.entries.push_back(entry);
    accumulated_bytes += entry_bytes;
    result.next_seq = entry.seq;
  }

  return result;
}

CobaltLogCollector::Stats CobaltLogCollector::SnapshotStats() const {
  base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
  base::AutoLock lock(lock_);
  Stats stats;
  stats.active = active_consumers_.load(std::memory_order_relaxed) > 0;
  stats.buffered_entries = entries_.size();
  stats.buffered_bytes = buffered_bytes_;
  stats.dropped_count = dropped_count_;
  stats.latest_seq = next_seq_ > 1 ? next_seq_ - 1 : 0;
  return stats;
}

// static
void CobaltLogCollector::DispatchNotification(
    scoped_refptr<NotifyState> notify_state,
    uint64_t generation) {
  base::RepeatingClosure callback;
  {
    base::AutoReset<bool> reentrancy_guard(&g_in_cobalt_log_collector, true);
    base::AutoLock notify_lock(notify_state->lock);
    if (!notify_state->collector) {
      return;
    }
    callback = notify_state->collector->TakePendingNotification(generation);
  }
  if (callback) {
    callback.Run();
  }
}

base::RepeatingClosure CobaltLogCollector::TakePendingNotification(
    uint64_t generation) {
  base::AutoLock lock(lock_);
  if (!notify_pending_ || generation != notify_generation_) {
    return base::RepeatingClosure();
  }
  notify_pending_ = false;
  return notify_callback_;
}

}  // namespace cobalt
