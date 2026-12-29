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

#ifndef COBALT_WASM_HOST_NETWORK_FETCH_BACKEND_H_
#define COBALT_WASM_HOST_NETWORK_FETCH_BACKEND_H_

#include <stdint.h>

#include <memory>
#include <string>

#include "base/containers/span.h"
#include "cobalt/wasm/gen/host/fetch_host.h"

namespace cobalt::wasm {

// The transport of the interface fetch: what sends a request and gives the
// bytes of its response. The host code of fetch.widl is built on it, and
// knows nothing of the network stack. The embedder implements it, and gives
// one to the env of an instance when it creates the env, which owns it. In
// Cobalt that is Blink, which makes the request as it makes one of fetch().
//
// A backend is used on the instance's thread: Start(), and the functions and
// the destructor of a request, are called there. It can call the client of a
// request on any thread.
class FetchBackend {
 public:
  // What a request tells the host code. The backend calls it on any thread,
  // and at any time: also inside Start() and inside a function of Request.
  // The host code does nothing in these functions but post a task to the
  // instance's thread: it never runs the guest inside one of them.
  class Client {
   public:
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // The response has come: its status and its headers. Once, and before
    // OnReadable().
    virtual void OnResponse(int http_status) = 0;

    // Request::Read() can give something other than 0 now: bytes of the
    // body, or its end. The backend calls it when the first of them has
    // come, and after a Read() that gave 0, when there is something again.
    // It can call it at other times too. Each call runs the ReadableCallback
    // of the guest, so a backend does not call it without a reason.
    virtual void OnReadable() = 0;

    // The request has an error, and has failed: the backend calls nothing
    // more. `net_error` is an error of //net, a negative number. It is
    // called once for a request that fails, also if Request::Read() has
    // given COBALT_FETCH_READ_ERROR already: a read tells no number. From
    // this call on, Request::Read() gives COBALT_FETCH_READ_ERROR.
    virtual void OnError(int net_error) = 0;

   protected:
    Client() = default;
    virtual ~Client() = default;
  };

  // One request. Destroying it ends the request: when its destructor has
  // returned, the backend calls the client no more, on any thread. A backend
  // that calls the client on another thread waits there for a call that is
  // in progress.
  class Request {
   public:
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;
    virtual ~Request() = default;

    // Copies bytes of the body into `data`, which is not empty. The result
    // is that of read() of fetch.widl: how many bytes, 0 if there is none
    // now, COBALT_FETCH_READ_END, or COBALT_FETCH_READ_ERROR. After a
    // result of 0 the backend calls Client::OnReadable() when the next
    // result is not 0. If the result is COBALT_FETCH_READ_ERROR and the
    // backend has not called Client::OnError() yet, it calls it soon.
    virtual int32_t Read(base::span<uint8_t> data) = 0;

    // The headers of the response, as the ResponseCallback of fetch.widl
    // has them: those that script of a page can read from the response of
    // fetch(), each name once, in any order, and in UTF-8. It is empty until
    // the backend has called Client::OnResponse().
    //
    // The request owns the headers, and the text of their names and values:
    // they are valid until the request is destroyed. The host code gives
    // them to the ResponseCallback, which borrows them until the guest has
    // taken the payload of the call. The guest takes it before it runs the
    // code of the app, which is what can close the request.
    virtual base::span<const CobaltFetchHeader> GetResponseHeaders() = 0;

   protected:
    Request() = default;
  };

  FetchBackend(const FetchBackend&) = delete;
  FetchBackend& operator=(const FetchBackend&) = delete;
  virtual ~FetchBackend() = default;

  // Starts a request. `request` is the `Request` of fetch.widl as it is in
  // the guest's memory (R16.35), and is valid during the call only: the
  // backend copies what it keeps. Its enums have values that fetch.widl
  // declares, and a GET or a HEAD has no body: the host code has checked
  // that. `client` outlives the result.
  //
  // The backend reads each string and array of `request` with get(), once.
  // If one of them is not inside the guest's memory, that get() reports a
  // fault and gives nothing: the instance is dead. So the backend looks at
  // WasmEnv::Current() after its last read, and before it sends anything:
  // if it is null, the result is null, and no request is made of what was
  // read in part.
  //
  // The result is null also if the request can't be made: its URL or a
  // header is not what it has to be.
  //
  // When the result is null, the backend sets `*error` to why, for start()
  // of fetch.widl to give the guest. `error` is not null.
  virtual std::unique_ptr<Request> Start(
      const guest::CobaltFetchRequest& request,
      Client* client,
      std::string* error) = 0;

 protected:
  FetchBackend() = default;
};

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_HOST_NETWORK_FETCH_BACKEND_H_
