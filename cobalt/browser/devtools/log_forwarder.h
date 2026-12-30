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

#ifndef COBALT_BROWSER_DEVTOOLS_LOG_FORWARDER_H_
#define COBALT_BROWSER_DEVTOOLS_LOG_FORWARDER_H_

#include <string>
#include <vector>

#include "base/containers/circular_deque.h"
#include "base/functional/callback.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"

namespace cobalt {

// Copies the lines that native code logs with LOG() on any thread, and passes
// them in order and in batches to a sink. The platform still gets every line.
//
// Lines are only captured between Start() and Stop(). They wait in a queue
// until there is a sink. Start() can be called before threads exist, but all
// calls must be made on the same thread. The sink runs on that thread too.
class LogForwarder {
 public:
  struct Entry {
    logging::LogSeverity severity;
    std::string file;  // Without the directory.
    int line;
    base::Time time;
    std::string text;
  };

  using Sink = base::RepeatingCallback<void(std::vector<Entry> entries)>;

  // When more lines than this are waiting, the oldest are replaced by an entry
  // that says how many were dropped.
  static constexpr size_t kMaxQueuedEntries = 2048;
  static constexpr size_t kMaxTextBytes = 4 * 1024;

  static LogForwarder& GetInstance();

  LogForwarder(const LogForwarder&) = delete;
  LogForwarder& operator=(const LogForwarder&) = delete;

  void Start();
  void SetSink(Sink sink);
  void Stop();

 private:
  friend class base::NoDestructor<LogForwarder>;

  LogForwarder();
  ~LogForwarder() = delete;

  static bool OnLogMessage(int severity,
                           const char* file,
                           int line,
                           size_t message_start,
                           const std::string& message);

  void Enqueue(Entry entry);
  void Flush();
  void Deliver(std::vector<Entry> entries);

  // Only used on the thread that called SetSink().
  Sink sink_;

  base::Lock lock_;
  base::circular_deque<Entry> queue_ GUARDED_BY(lock_);
  size_t dropped_ GUARDED_BY(lock_) = 0;
  bool flush_pending_ GUARDED_BY(lock_) = false;
  scoped_refptr<base::SequencedTaskRunner> flush_runner_ GUARDED_BY(lock_);
  scoped_refptr<base::SequencedTaskRunner> sink_runner_ GUARDED_BY(lock_);
};

}  // namespace cobalt

#endif  // COBALT_BROWSER_DEVTOOLS_LOG_FORWARDER_H_
