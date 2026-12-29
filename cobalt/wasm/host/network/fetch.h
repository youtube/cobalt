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

#ifndef COBALT_WASM_HOST_NETWORK_FETCH_H_
#define COBALT_WASM_HOST_NETWORK_FETCH_H_

#include <stdint.h>

#include <memory>

#include "base/containers/span.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/gen/host/fetch_host.h"
#include "cobalt/wasm/host/core/wasm_env.h"
#include "cobalt/wasm/host/core/wasm_resource.h"
#include "cobalt/wasm/host/network/fetch_backend.h"

namespace cobalt::wasm {

// A request of fetch.widl. The env of the instance owns it, as a resource:
// start() gives it to the env, and close() removes it. It has the request
// of the backend, and tells the guest what that request tells it.
//
// Every function of the request runs on one thread, the thread of the Wasm
// instance: the imports, and the Handle*() functions. The backend can tell
// the request something on any thread, and at any time, also while an import
// is running, when the guest must not be run (R7.15). So the On*() functions
// do nothing there but post a Handle*() function to the instance's thread,
// as those of Player do. The request needs no lock: all that it knows of
// itself is read and written in the imports and in the Handle*() functions.
//
// The request does not keep whether the guest has read, or has been told
// that it can: read() asks the backend, and the ReadableCallback runs each
// time that the backend says OnReadable().
class Fetch final : public WasmResource, public FetchBackend::Client {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kFetch;

  // `env` is the instance of the request, and is not null. The callbacks
  // are those of start() of fetch.widl. The caller starts the request, and
  // then gives it to that env, with AddResource().
  Fetch(const WasmEnvPtr& env,
        CobaltFetchResponseCallback response_callback,
        CobaltFetchReadableCallback readable_callback,
        CobaltFetchErrorCallback error_callback);
  ~Fetch() override;

  // Starts the request, with the fetch backend of the env. `request` is the
  // guest's request, in the guest's memory: the backend reads its strings
  // and arrays, so the instance can be dead after this. False if the env has
  // no backend, or if the backend makes no request: `*error` then says why,
  // and the caller destroys this object.
  bool Start(const guest::CobaltFetchRequest& request, std::string* error);

  // read() of fetch.widl.
  int32_t Read(base::span<uint8_t> data);

 private:
  // WasmResource:
  void OnWasmEnvShutdown() override;

  // FetchBackend::Client, on any thread. Each posts the Handle*() function
  // of the same name below to the instance's thread, and does nothing else.
  void OnResponse(int http_status) override;
  void OnReadable() override;
  void OnError(int net_error) override;

  // On the instance's thread: what the backend has told. Each runs a
  // callback of the guest, if the guest is to be told. `this` can be gone
  // when it returns: the guest can close the request in a callback of the
  // request.
  void HandleResponse(int32_t status);
  void HandleReadable();
  void HandleError(int32_t error);

  const WasmEnvPtr env_;
  // Of the instance's thread. The On*() functions post to it on any thread.
  const scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  const CobaltFetchResponseCallback response_callback_;
  const CobaltFetchReadableCallback readable_callback_;
  const CobaltFetchErrorCallback error_callback_;
  std::unique_ptr<FetchBackend::Request> request_;
  // Whether the request has an error: HandleError() has run. From then on
  // read() gives READ_ERROR, and no other callback of the guest runs.
  bool has_error_ = false;
  // Set in the constructor, and the same from then on: an On*() function
  // copies it on the thread of the backend. A weak pointer may be copied on
  // any thread. The factory may not be asked for one there.
  base::WeakPtr<Fetch> weak_this_;
  // For the tasks of the Handle*() functions. They do not run once the
  // request is closed.
  base::WeakPtrFactory<Fetch> weak_factory_{this};
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_NETWORK_FETCH_H_
