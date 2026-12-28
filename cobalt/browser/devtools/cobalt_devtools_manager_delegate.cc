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

#include <optional>
#include <string>
#include <utility>

#include "base/check.h"
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/values.h"
#include "cobalt/browser/switches.h"
#include "content/public/browser/devtools_agent_host.h"
#include "content/public/browser/devtools_agent_host_client_channel.h"
#include "third_party/inspector_protocol/crdtp/dispatch.h"
#include "third_party/inspector_protocol/crdtp/json.h"
#include "third_party/inspector_protocol/crdtp/span.h"

namespace cobalt {

namespace {

const char* ToProtocolLevel(logging::LogSeverity severity) {
  if (severity >= logging::LOGGING_ERROR) {
    return "error";
  }
  if (severity == logging::LOGGING_WARNING) {
    return "warning";
  }
  return severity == logging::LOGGING_INFO ? "info" : "verbose";
}

std::vector<uint8_t> ToLogEntryAdded(const LogForwarder::Entry& entry) {
  auto params =
      base::Value::Dict()
          .Set("source", "other")
          .Set("level", ToProtocolLevel(entry.severity))
          .Set("text", base::StrCat({"[Cobalt] ", entry.text}))
          .Set("timestamp", entry.time.InMillisecondsFSinceUnixEpoch());
  if (!entry.file.empty()) {
    params.Set("url", entry.file);
    params.Set("lineNumber", entry.line - 1);  // The protocol counts from 0.
  }
  const std::optional<std::string> json = base::WriteJson(
      base::Value::Dict()
          .Set("method", "Log.entryAdded")
          .Set("params", base::Value::Dict().Set("entry", std::move(params))));
  CHECK(json);
  std::vector<uint8_t> message;
  crdtp::json::ConvertJSONToCBOR(crdtp::SpanFrom(*json), &message);
  return message;
}

std::vector<uint8_t> DroppedNotice(size_t count) {
  return ToLogEntryAdded(
      {logging::LOGGING_WARNING, std::string(), 0, base::Time::Now(),
       base::StrCat({base::NumberToString(count), " log lines dropped"})});
}

}  // namespace

CobaltDevToolsManagerDelegate::CobaltDevToolsManagerDelegate(
    content::BrowserContext* browser_context)
    : content::ShellDevToolsManagerDelegate(browser_context) {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kEnableDevToolsNativeLogs)) {
    SetNativeLoggingEnabled(true);
  }
}

CobaltDevToolsManagerDelegate::~CobaltDevToolsManagerDelegate() {
  SetNativeLoggingEnabled(false);
}

void CobaltDevToolsManagerDelegate::ClientDetached(
    content::DevToolsAgentHostClientChannel* channel) {
  log_clients_.erase(channel);
  content::ShellDevToolsManagerDelegate::ClientDetached(channel);
}

void CobaltDevToolsManagerDelegate::HandleCommand(
    content::DevToolsAgentHostClientChannel* channel,
    base::span<const uint8_t> message,
    NotHandledCallback callback) {
  const crdtp::Dispatchable command(crdtp::SpanFrom(message));
  if (!command.ok() || channel->GetAgentHost()->GetType() !=
                           content::DevToolsAgentHost::kTypePage) {
    std::move(callback).Run(message);
    return;
  }

  const auto is_method = [&command](const std::string& name) {
    return crdtp::SpanEquals(command.Method(), crdtp::SpanFrom(name));
  };
  if (is_method("Cobalt.setNativeLogging")) {
    HandleSetNativeLogging(channel, command);
    return;
  }

  // The page handles the Log domain as well, for its own messages.
  bool is_new_client = false;
  if (is_method("Log.enable")) {
    is_new_client = log_clients_.insert(channel).second;
  } else if (is_method("Log.disable")) {
    log_clients_.erase(channel);
  } else if (is_method("Log.clear")) {
    ClearBacklog();
  }
  std::move(callback).Run(message);
  if (is_new_client) {
    ReplayBacklog(channel);
  }
}

void CobaltDevToolsManagerDelegate::HandleSetNativeLogging(
    content::DevToolsAgentHostClientChannel* channel,
    const crdtp::Dispatchable& command) {
  std::string json;
  crdtp::json::ConvertCBORToJSON(command.Params(), &json);
  const std::optional<base::Value::Dict> params =
      base::JSONReader::ReadDict(json);
  const std::optional<bool> enabled =
      params ? params->FindBool("enabled") : std::nullopt;
  if (!enabled) {
    channel->DispatchProtocolMessageToClient(
        crdtp::CreateErrorResponse(command.CallId(),
                                   crdtp::DispatchResponse::InvalidParams(
                                       "'enabled' must be a boolean"))
            ->Serialize());
    return;
  }
  SetNativeLoggingEnabled(*enabled);
  channel->DispatchProtocolMessageToClient(
      crdtp::CreateResponse(command.CallId(), nullptr)->Serialize());
}

void CobaltDevToolsManagerDelegate::SetNativeLoggingEnabled(bool enabled) {
  if (enabled) {
    LogForwarder::GetInstance().Start(
        base::BindRepeating(&CobaltDevToolsManagerDelegate::OnLogEntries,
                            weak_ptr_factory_.GetWeakPtr()));
  } else {
    LogForwarder::GetInstance().Stop();
    ClearBacklog();
  }
}

void CobaltDevToolsManagerDelegate::OnLogEntries(
    std::vector<LogForwarder::Entry> entries,
    size_t dropped) {
  std::vector<std::vector<uint8_t>> messages;
  if (dropped) {
    messages.push_back(DroppedNotice(dropped));
  }
  for (const auto& entry : entries) {
    messages.push_back(ToLogEntryAdded(entry));
  }
  for (auto& message : messages) {
    for (auto& client : log_clients_) {
      client->DispatchProtocolMessageToClient(message);
    }
    if (backlog_.size() == kMaxBacklog) {
      backlog_.pop_front();
      ++backlog_dropped_;
    }
    backlog_.push_back(std::move(message));
  }
}

void CobaltDevToolsManagerDelegate::ReplayBacklog(
    content::DevToolsAgentHostClientChannel* channel) {
  if (backlog_dropped_) {
    channel->DispatchProtocolMessageToClient(DroppedNotice(backlog_dropped_));
  }
  for (const auto& message : backlog_) {
    channel->DispatchProtocolMessageToClient(message);
  }
}

void CobaltDevToolsManagerDelegate::ClearBacklog() {
  backlog_.clear();
  backlog_dropped_ = 0;
}

}  // namespace cobalt
