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

// Generated from fetch.widl. The host API of the interface `fetch`: its
// constants and types, and the functions that host code implements (imports)
// and calls (exports). Do not edit.
//
// Requests over HTTP, made as fetch() of the web makes them: with the cookies
// of the app, under the same-origin policy and CORS. The app starts a
// request, is told with callbacks when its response has come and when bytes
// of its body can be read, and reads them into its own memory.
//
// A request is named by a handle, which start() gives. An import does nothing
// if its `request` is not the handle of a request. Its result is then 0.
//
// To change this file, change the IDL file and run
// cobalt/wasm/tools/regen.py.

#ifndef COBALT_WASM_GEN_HOST_FETCH_HOST_H_
#define COBALT_WASM_GEN_HOST_FETCH_HOST_H_

#include <stddef.h>
#include <stdint.h>

#include <string_view>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "cobalt/wasm/host/core/guest.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

// The method of a request. As `method` of fetch().
enum CobaltFetchMethod : uint32_t {
  COBALT_FETCH_METHOD_GET = 0,
  COBALT_FETCH_METHOD_POST = 1,
  COBALT_FETCH_METHOD_HEAD = 2,
  COBALT_FETCH_METHOD_PUT = 3,
  COBALT_FETCH_METHOD_DELETE = 4,
  COBALT_FETCH_METHOD_PATCH = 5,
  COBALT_FETCH_METHOD_OPTIONS = 6,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltFetchMethod value) {
  switch (value) {
    case COBALT_FETCH_METHOD_GET:
    case COBALT_FETCH_METHOD_POST:
    case COBALT_FETCH_METHOD_HEAD:
    case COBALT_FETCH_METHOD_PUT:
    case COBALT_FETCH_METHOD_DELETE:
    case COBALT_FETCH_METHOD_PATCH:
    case COBALT_FETCH_METHOD_OPTIONS:
      return true;
  }
  return false;
}

// Whether a request carries the credentials of the app: its cookies, and what
// else the platform keeps for a server. As `credentials` of fetch().
enum CobaltFetchCredentials : uint32_t {
  // Never.
  COBALT_FETCH_CREDENTIALS_OMIT = 0,
  // If the URL of the request has the origin of the app.
  COBALT_FETCH_CREDENTIALS_SAME_ORIGIN = 1,
  // Always.
  COBALT_FETCH_CREDENTIALS_INCLUDE = 2,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltFetchCredentials value) {
  switch (value) {
    case COBALT_FETCH_CREDENTIALS_OMIT:
    case COBALT_FETCH_CREDENTIALS_SAME_ORIGIN:
    case COBALT_FETCH_CREDENTIALS_INCLUDE:
      return true;
  }
  return false;
}

// How a request uses the HTTP cache of the platform. As `cache` of fetch(),
// which also has "only-if-cached": that one is for requests that never leave
// the origin of the app, which a request here can.
enum CobaltFetchCache : uint32_t {
  // As the platform does for any request: a fresh response of the cache is
  // used, and a stale one is checked with the server.
  COBALT_FETCH_CACHE_DEFAULT = 0,
  // The response is not read from the cache, and is not written to it.
  COBALT_FETCH_CACHE_NO_STORE = 1,
  // The response is not read from the cache, and is written to it.
  COBALT_FETCH_CACHE_RELOAD = 2,
  // A response of the cache is checked with the server before it is used.
  COBALT_FETCH_CACHE_NO_CACHE = 3,
  // A response of the cache is used, also a stale one. The network is asked
  // only if the cache has none.
  COBALT_FETCH_CACHE_FORCE_CACHE = 4,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltFetchCache value) {
  switch (value) {
    case COBALT_FETCH_CACHE_DEFAULT:
    case COBALT_FETCH_CACHE_NO_STORE:
    case COBALT_FETCH_CACHE_RELOAD:
    case COBALT_FETCH_CACHE_NO_CACHE:
    case COBALT_FETCH_CACHE_FORCE_CACHE:
      return true;
  }
  return false;
}

// How urgent a request is, next to the other requests of the app. A hint: the
// platform decides. As `priority` of fetch().
enum CobaltFetchPriority : uint32_t {
  COBALT_FETCH_PRIORITY_AUTO = 0,
  COBALT_FETCH_PRIORITY_LOW = 1,
  COBALT_FETCH_PRIORITY_HIGH = 2,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltFetchPriority value) {
  switch (value) {
    case COBALT_FETCH_PRIORITY_AUTO:
    case COBALT_FETCH_PRIORITY_LOW:
    case COBALT_FETCH_PRIORITY_HIGH:
      return true;
  }
  return false;
}

// How much of the referrer a request tells the server, in its Referer
// header. The referrer is that of the app: a request can't name another. As
// `referrerPolicy` of fetch().
enum CobaltFetchReferrerPolicy : uint32_t {
  // The policy of the app.
  COBALT_FETCH_REFERRER_POLICY_DEFAULT = 0,
  COBALT_FETCH_REFERRER_POLICY_NO_REFERRER = 1,
  COBALT_FETCH_REFERRER_POLICY_NO_REFERRER_WHEN_DOWNGRADE = 2,
  COBALT_FETCH_REFERRER_POLICY_SAME_ORIGIN = 3,
  COBALT_FETCH_REFERRER_POLICY_ORIGIN = 4,
  COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN = 5,
  COBALT_FETCH_REFERRER_POLICY_ORIGIN_WHEN_CROSS_ORIGIN = 6,
  COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN_WHEN_CROSS_ORIGIN = 7,
  COBALT_FETCH_REFERRER_POLICY_UNSAFE_URL = 8,
};

// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltFetchReferrerPolicy value) {
  switch (value) {
    case COBALT_FETCH_REFERRER_POLICY_DEFAULT:
    case COBALT_FETCH_REFERRER_POLICY_NO_REFERRER:
    case COBALT_FETCH_REFERRER_POLICY_NO_REFERRER_WHEN_DOWNGRADE:
    case COBALT_FETCH_REFERRER_POLICY_SAME_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_ORIGIN_WHEN_CROSS_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_STRICT_ORIGIN_WHEN_CROSS_ORIGIN:
    case COBALT_FETCH_REFERRER_POLICY_UNSAFE_URL:
      return true;
  }
  return false;
}

// A header, of a request or of a response.
struct CobaltFetchHeader {
  std::string_view name;
  std::string_view value;
};

namespace guest {

// `CobaltFetchHeader` as it is in the guest's memory and in a payload.
struct CobaltFetchHeader {
  guest::string_view name;
  guest::string_view value;
};
static_assert(sizeof(CobaltFetchHeader) == 16 &&
              alignof(CobaltFetchHeader) == 4);
static_assert(offsetof(CobaltFetchHeader, name) == 0);
static_assert(offsetof(CobaltFetchHeader, value) == 8);

}  // namespace guest

// What start() sends.
struct CobaltFetchRequest {
  // An absolute URL, of the scheme https or http.
  std::string_view url;
  CobaltFetchMethod method;
  // The headers that the app adds. The platform adds its own, such as the
  // cookies. A header that script of a page can't set can't be set here.
  base::span<const CobaltFetchHeader> headers;
  // The body. Empty for no body: a GET and a HEAD have none.
  base::span<const uint8_t> body;
  CobaltFetchCredentials credentials;
  CobaltFetchCache cache;
  CobaltFetchPriority priority;
  CobaltFetchReferrerPolicy referrer_policy;
};

namespace guest {

// `CobaltFetchRequest` as it is in the guest's memory and in a payload.
struct CobaltFetchRequest {
  guest::string_view url;
  CobaltFetchMethod method;
  guest::span<const guest::CobaltFetchHeader> headers;
  guest::span<const uint8_t> body;
  CobaltFetchCredentials credentials;
  CobaltFetchCache cache;
  CobaltFetchPriority priority;
  CobaltFetchReferrerPolicy referrer_policy;
};
static_assert(sizeof(CobaltFetchRequest) == 44 &&
              alignof(CobaltFetchRequest) == 4);
static_assert(offsetof(CobaltFetchRequest, url) == 0);
static_assert(offsetof(CobaltFetchRequest, method) == 8);
static_assert(offsetof(CobaltFetchRequest, headers) == 12);
static_assert(offsetof(CobaltFetchRequest, body) == 20);
static_assert(offsetof(CobaltFetchRequest, credentials) == 28);
static_assert(offsetof(CobaltFetchRequest, cache) == 32);
static_assert(offsetof(CobaltFetchRequest, priority) == 36);
static_assert(offsetof(CobaltFetchRequest, referrer_policy) == 40);

}  // namespace guest

// Results of read() that are not a count of bytes.
// The body has ended: every byte of it was read.
inline constexpr int32_t COBALT_FETCH_READ_END = -1;

// The request has an error: its ErrorCallback has run, or runs soon.
inline constexpr int32_t COBALT_FETCH_READ_ERROR = -2;

// The response has come: its status and its headers. `status` is the HTTP
// status. It runs once, and before the ReadableCallback of the request. A
// redirect is followed, and is not told.
//
// `headers` has the headers of the response that script of a page can read
// from the response of fetch(): not `Set-Cookie`, and of a server of another
// origin only those that CORS lets the app read. Each name is there once,
// with the values of its fields joined with ", ". A name is as the server
// sent it, in upper or in lower case, so the app compares names without
// regard to case. The headers are in no order that the app can rely on. The
// app copies what it keeps: the headers are those of the host during the
// callback only, and the host gives them once.
// typedef void ResponseCallback(int32_t status, ARRAY(Header) headers);
using CobaltFetchResponseCallback =
    base::RepeatingCallback<void(int32_t status,
                                 base::span<const CobaltFetchHeader> headers)>;

// A read() can give something now: bytes of the body, or its end. It runs
// when the first of them has come, and after a read() has given 0, when
// there is something again. That is all that the host promises: it can run
// at other times too, and a read() in it can give 0. An app whose last
// read() gave bytes may not be told of those that are left, or of those that
// come: so it calls read() until that gives 0, READ_END or READ_ERROR.
// typedef void ReadableCallback();
using CobaltFetchReadableCallback = base::RepeatingCallback<void()>;

// The request has an error, and has failed: no connection, a response that
// the app may not read, a connection that is lost in the middle of the body.
// It runs once, and no callback of the request runs after it. `error` is the
// error of the network stack of the platform, a negative number, for a log.
// From the error on, read() gives READ_ERROR, also before this callback has
// run: the bytes of the body that the app has not read are lost. A status
// such as 404 is not an error: it is the status of a response.
// typedef void ErrorCallback(int32_t error);
using CobaltFetchErrorCallback = base::RepeatingCallback<void(int32_t error)>;

// Imports: the host implements these.

// Starts a request. The host copies what it needs of `request` before it
// returns. The callbacks are those of the request for as long as it exists,
// and none of them runs before start() has returned. The result is 0 if the
// platform has no network for the app, if `url` or a header is not what it
// has to be, if a GET or a HEAD has a body, or if the instance has too many
// resources: `error_message` then says why.
//
// `error_message` receives the reason when start() returns 0 (see
// ErrorMessage). start() does not write it otherwise.
// MODULE_IMPORT Handle start(Request request,
//                            ResponseCallback response_callback,
//                            ReadableCallback readable_callback,
//                            ErrorCallback error_callback,
//                            ErrorMessage* error_message);
CobaltRuntimeHandle cobalt_fetch_start(
    const WasmEnvPtr& env,
    const guest::CobaltFetchRequest& request,
    CobaltFetchResponseCallback response_callback,
    CobaltFetchReadableCallback readable_callback,
    CobaltFetchErrorCallback error_callback,
    CobaltRuntimeErrorMessage* error_message);

// Copies bytes of the body that have come into `data`, from its start. The
// result is how many: at most the count of `data`. It is 0 if no byte has
// come that was not read: the ReadableCallback runs when one has. It is
// READ_END when the body has ended, and READ_ERROR when the request has an
// error. With a count of 0 the result is 0, whatever has come, and nothing
// changes: the ReadableCallback does not run because of it. Bytes that are
// not read stay with the host, which takes no more from the network than it
// has room for.
// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
int32_t cobalt_fetch_read(const WasmEnvPtr& env,
                          CobaltRuntimeHandle request,
                          base::span<uint8_t> data);

// Ends a request: its callbacks do not run again, and the handle is not one
// of a request any more. The app closes every request, also one that has
// ended or has an error. A callback of a request can close that request.
// MODULE_IMPORT void close(Handle request);
void cobalt_fetch_close(const WasmEnvPtr& env, CobaltRuntimeHandle request);

}  // namespace cobalt::wasm

#endif  // COBALT_WASM_GEN_HOST_FETCH_HOST_H_
