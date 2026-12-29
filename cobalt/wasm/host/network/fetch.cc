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

#include "cobalt/wasm/host/network/fetch.h"

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/single_thread_task_runner.h"

namespace cobalt::wasm {

Fetch::Fetch(const WasmEnvPtr& env,
             CobaltFetchResponseCallback response_callback,
             CobaltFetchReadableCallback readable_callback,
             CobaltFetchErrorCallback error_callback)
    : WasmResource(kType),
      env_(env),
      task_runner_(env->task_runner()),
      response_callback_(std::move(response_callback)),
      readable_callback_(std::move(readable_callback)),
      error_callback_(std::move(error_callback)) {
  weak_this_ = weak_factory_.GetWeakPtr();
}

Fetch::~Fetch() {
  // The request of the backend goes first: when it is gone, the backend
  // calls no On*() function any more, on any thread. The tasks that they
  // have posted and that have not run yet never will: their weak pointers
  // are null.
  request_.reset();
}

bool Fetch::Start(const guest::CobaltFetchRequest& request,
                  std::string* error) {
  DCHECK(!request_);
  // The env is not null: the import has read no string or array of the
  // guest yet.
  FetchBackend* backend = env_->fetch_backend();
  if (!backend) {
    *error = "Network unavailable";
    return false;
  }
  // The backend can call OnResponse(), OnReadable() or OnError() in here:
  // they post, and run nothing of the guest.
  request_ = backend->Start(request, this, error);
  return !!request_;
}

int32_t Fetch::Read(base::span<uint8_t> data) {
  if (data.empty()) {
    // Nothing changes: the backend is not asked, and owes no OnReadable()
    // for this result of 0.
    return 0;
  }
  if (has_error_ || !request_) {
    // The request has an error: the bytes of the body that were not read
    // are lost. Or the instance is shutting down.
    return COBALT_FETCH_READ_ERROR;
  }
  // The backend knows of an error before HandleError() has run, and when it
  // finds one in here: the result is READ_ERROR then too, and the
  // ErrorCallback follows. After a result of 0 the backend says OnReadable()
  // when there is something again.
  return request_->Read(data);
}

void Fetch::OnWasmEnvShutdown() {
  // The request of the backend goes before the env does: the backend
  // belongs to the env. From then on the backend calls nothing here.
  request_.reset();
  weak_factory_.InvalidateWeakPtrs();
}

// The three functions of the backend's client run on any thread, and also
// while an import of the guest is running. Each posts its Handle*()
// function to the instance's thread, and does nothing else: it reads only
// `task_runner_` and `weak_this_`, which never change. The tasks run in the
// order in which the backend called.

void Fetch::OnResponse(int http_status) {
  task_runner_->PostTask(FROM_HERE, base::BindOnce(&Fetch::HandleResponse,
                                                   weak_this_, http_status));
}

void Fetch::OnReadable() {
  task_runner_->PostTask(FROM_HERE,
                         base::BindOnce(&Fetch::HandleReadable, weak_this_));
}

void Fetch::OnError(int net_error) {
  task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&Fetch::HandleError, weak_this_, net_error));
}

// The three functions below run on the instance's thread, from a task, so
// no import of the guest is running. Each does nothing on a dead instance,
// where no callback runs any more. Each runs a callback of the guest as the
// last thing that it does. The callback does nothing if the guest has
// dropped it. The guest can close the request in it, which destroys `this`,
// and with it the callback that is running: Run() keeps what it needs of
// the callback by itself. Nothing of `this` is used after it.

void Fetch::HandleResponse(int32_t status) {
  if (!env_ || has_error_ || !request_) {
    return;
  }
  // The headers are those of the request of the backend, which owns them.
  response_callback_.Run(status, request_->GetResponseHeaders());
}

void Fetch::HandleReadable() {
  if (!env_ || has_error_) {
    return;
  }
  // Each time that the backend has said so. The guest can have read these
  // bytes already, in another callback: its read() then gives 0, which
  // fetch.widl allows.
  readable_callback_.Run();
}

void Fetch::HandleError(int32_t error) {
  if (!env_ || has_error_) {
    return;
  }
  // The ErrorCallback is the last callback of a request: a task of
  // HandleResponse() or HandleReadable() that runs after this one does
  // nothing. One that was posted before this one has run already.
  has_error_ = true;
  error_callback_.Run(error);
}

}  // namespace cobalt::wasm
