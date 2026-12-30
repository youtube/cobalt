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
#include <string_view>
#include <utility>

#include "base/auto_reset.h"
#include "base/check.h"
#include "base/functional/bind.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"

namespace cobalt {

namespace {

constexpr base::TimeDelta kFlushDelay = base::Milliseconds(50);

// Set while this thread runs forwarder code. Lines logged meanwhile are not
// captured, which avoids deadlocks and endless loops.
constinit thread_local bool t_in_forwarder = false;

}  // namespace

// static
LogForwarder& LogForwarder::GetInstance() {
  static base::NoDestructor<LogForwarder> instance;
  return *instance;
}

LogForwarder::LogForwarder() = default;

void LogForwarder::Start() {
  // Only one handler can be installed. The GPU service has one too, but not
  // when it runs in the browser process, as it does in Cobalt.
  CHECK(!logging::GetLogMessageHandler() ||
        logging::GetLogMessageHandler() == &LogForwarder::OnLogMessage);
  logging::SetLogMessageHandler(&LogForwarder::OnLogMessage);
}

void LogForwarder::SetSink(Sink sink) {
  sink_ = std::move(sink);
  {
    base::AutoReset<bool> in_forwarder(&t_in_forwarder, true);
    base::AutoLock lock(lock_);
    flush_runner_ = base::ThreadPool::CreateSequencedTaskRunner({});
    sink_runner_ = base::SequencedTaskRunner::GetCurrentDefault();
  }
  Flush();
}

void LogForwarder::Stop() {
  if (logging::GetLogMessageHandler() != &LogForwarder::OnLogMessage) {
    return;
  }
  logging::SetLogMessageHandler(nullptr);
  sink_.Reset();
  base::AutoReset<bool> in_forwarder(&t_in_forwarder, true);
  base::AutoLock lock(lock_);
  flush_runner_.reset();
  queue_.clear();
  dropped_ = 0;
}

// static
bool LogForwarder::OnLogMessage(int severity,
                                const char* file,
                                int line,
                                size_t message_start,
                                const std::string& message) {
  // content logs the page's own console messages with this file name.
  if (t_in_forwarder || std::string_view(file) == "CONSOLE") {
    return false;
  }
  base::AutoReset<bool> in_forwarder(&t_in_forwarder, true);

  std::string_view name(file);
  name.remove_prefix(name.find_last_of('/') + 1);
  std::string text(base::TrimWhitespaceASCII(
      std::string_view(message).substr(message_start), base::TRIM_TRAILING));
  if (text.size() > kMaxTextBytes) {
    text.resize(kMaxTextBytes);
    text += "...";
  }
  if (!base::IsStringUTF8AllowingNoncharacters(text)) {
    text = base::UTF16ToUTF8(base::UTF8ToUTF16(text));
  }
  GetInstance().Enqueue(
      {severity, std::string(name), line, base::Time::Now(), std::move(text)});
  return false;
}

void LogForwarder::Enqueue(Entry entry) {
  base::AutoLock lock(lock_);
  if (queue_.size() == kMaxQueuedEntries) {
    queue_.pop_front();
    ++dropped_;
  }
  queue_.push_back(std::move(entry));
  if (flush_pending_ || !flush_runner_) {
    return;
  }
  flush_pending_ = true;
  // Goes through the thread pool because waking the main thread's message pump
  // takes much longer, and must not slow down the thread that logs.
  flush_runner_->PostDelayedTask(
      FROM_HERE, base::BindOnce(&LogForwarder::Flush, base::Unretained(this)),
      kFlushDelay);
}

void LogForwarder::Flush() {
  base::AutoReset<bool> in_forwarder(&t_in_forwarder, true);
  base::circular_deque<Entry> queue;
  size_t dropped;
  scoped_refptr<base::SequencedTaskRunner> sink_runner;
  {
    base::AutoLock lock(lock_);
    flush_pending_ = false;
    queue.swap(queue_);
    dropped = std::exchange(dropped_, 0);
    sink_runner = sink_runner_;
  }
  std::vector<Entry> entries(std::make_move_iterator(queue.begin()),
                             std::make_move_iterator(queue.end()));
  if (dropped) {
    entries.insert(
        entries.begin(),
        {logging::LOGGING_WARNING, std::string(), 0, entries.front().time,
         base::StrCat({base::NumberToString(dropped), " log lines dropped"})});
  }
  sink_runner->PostTask(
      FROM_HERE, base::BindOnce(&LogForwarder::Deliver, base::Unretained(this),
                                std::move(entries)));
}

void LogForwarder::Deliver(std::vector<Entry> entries) {
  if (!sink_ || entries.empty()) {
    return;
  }
  base::AutoReset<bool> in_forwarder(&t_in_forwarder, true);
  sink_.Run(std::move(entries));
}

}  // namespace cobalt
