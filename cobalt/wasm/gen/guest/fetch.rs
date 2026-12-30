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

//! Generated from fetch.widl. The API of the interface `fetch`, for app code.
//!
//! To change this file, change the IDL file and run
//! cobalt/wasm/tools/regen.py.

// Requests over HTTP, made as fetch() of the web makes them: with the cookies
// of the app, under the same-origin policy and CORS. The app starts a
// request, is told with callbacks when its response has come and when bytes
// of its body can be read, and reads them into its own memory.
//
// A request is named by a handle, which start() gives. An import does nothing
// if its `request` is not the handle of a request. Its result is then 0.

use crate::fetch_glue;
use crate::runtime::{CobaltRuntimeErrorMessage, CobaltRuntimeHandle};

// The method of a request. As `method` of fetch().
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltFetchMethod(pub u32);

impl CobaltFetchMethod {
    pub const GET: Self = Self(0);
    pub const POST: Self = Self(1);
    pub const HEAD: Self = Self(2);
    pub const PUT: Self = Self(3);
    pub const DELETE: Self = Self(4);
    pub const PATCH: Self = Self(5);
    pub const OPTIONS: Self = Self(6);
}

// Whether a request carries the credentials of the app: its cookies, and what
// else the platform keeps for a server. As `credentials` of fetch().
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltFetchCredentials(pub u32);

impl CobaltFetchCredentials {
    // Never.
    pub const OMIT: Self = Self(0);
    // If the URL of the request has the origin of the app.
    pub const SAME_ORIGIN: Self = Self(1);
    // Always.
    pub const INCLUDE: Self = Self(2);
}

// How a request uses the HTTP cache of the platform. As `cache` of fetch(),
// which also has "only-if-cached": that one is for requests that never leave
// the origin of the app, which a request here can.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltFetchCache(pub u32);

impl CobaltFetchCache {
    // As the platform does for any request: a fresh response of the cache is
    // used, and a stale one is checked with the server.
    pub const DEFAULT: Self = Self(0);
    // The response is not read from the cache, and is not written to it.
    pub const NO_STORE: Self = Self(1);
    // The response is not read from the cache, and is written to it.
    pub const RELOAD: Self = Self(2);
    // A response of the cache is checked with the server before it is used.
    pub const NO_CACHE: Self = Self(3);
    // A response of the cache is used, also a stale one. The network is asked
    // only if the cache has none.
    pub const FORCE_CACHE: Self = Self(4);
}

// How urgent a request is, next to the other requests of the app. A hint: the
// platform decides. As `priority` of fetch().
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltFetchPriority(pub u32);

impl CobaltFetchPriority {
    pub const AUTO: Self = Self(0);
    pub const LOW: Self = Self(1);
    pub const HIGH: Self = Self(2);
}

// How much of the referrer a request tells the server, in its Referer
// header. The referrer is that of the app: a request can't name another. As
// `referrerPolicy` of fetch().
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltFetchReferrerPolicy(pub u32);

impl CobaltFetchReferrerPolicy {
    // The policy of the app.
    pub const DEFAULT: Self = Self(0);
    pub const NO_REFERRER: Self = Self(1);
    pub const NO_REFERRER_WHEN_DOWNGRADE: Self = Self(2);
    pub const SAME_ORIGIN: Self = Self(3);
    pub const ORIGIN: Self = Self(4);
    pub const STRICT_ORIGIN: Self = Self(5);
    pub const ORIGIN_WHEN_CROSS_ORIGIN: Self = Self(6);
    pub const STRICT_ORIGIN_WHEN_CROSS_ORIGIN: Self = Self(7);
    pub const UNSAFE_URL: Self = Self(8);
}

// A header, of a request or of a response.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltFetchHeader<'a> {
    pub name: &'a str,
    pub value: &'a str,
}

// What start() sends.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltFetchRequest<'a> {
    // An absolute URL, of the scheme https or http.
    pub url: &'a str,
    pub method: CobaltFetchMethod,
    // The headers that the app adds. The platform adds its own, such as the
    // cookies. A header that script of a page can't set can't be set here.
    pub headers: &'a [CobaltFetchHeader<'a>],
    // The body. Empty for no body: a GET and a HEAD have none.
    pub body: &'a [u8],
    pub credentials: CobaltFetchCredentials,
    pub cache: CobaltFetchCache,
    pub priority: CobaltFetchPriority,
    pub referrer_policy: CobaltFetchReferrerPolicy,
}

// Results of read() that are not a count of bytes.
// The body has ended: every byte of it was read.
pub const COBALT_FETCH_READ_END: i32 = -1;

// The request has an error: its ErrorCallback has run, or runs soon.
pub const COBALT_FETCH_READ_ERROR: i32 = -2;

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
pub struct CobaltFetchResponseCallback {
    pub(crate) id: u32,
}

impl CobaltFetchResponseCallback {
    pub fn new(
        f: impl FnMut(i32, &[CobaltFetchHeader<'_>]) + 'static,
    ) -> CobaltFetchResponseCallback {
        fetch_glue::new_cobalt_fetch_response_callback(f)
    }
}

// A read() can give something now: bytes of the body, or its end. It runs
// when the first of them has come, and after a read() has given 0, when
// there is something again. That is all that the host promises: it can run
// at other times too, and a read() in it can give 0. An app whose last
// read() gave bytes may not be told of those that are left, or of those that
// come: so it calls read() until that gives 0, READ_END or READ_ERROR.
// typedef void ReadableCallback();
pub struct CobaltFetchReadableCallback {
    pub(crate) id: u32,
}

impl CobaltFetchReadableCallback {
    pub fn new(f: impl FnMut() + 'static) -> CobaltFetchReadableCallback {
        fetch_glue::new_cobalt_fetch_readable_callback(f)
    }
}

// The request has an error, and has failed: no connection, a response that
// the app may not read, a connection that is lost in the middle of the body.
// It runs once, and no callback of the request runs after it. `error` is the
// error of the network stack of the platform, a negative number, for a log.
// From the error on, read() gives READ_ERROR, also before this callback has
// run: the bytes of the body that the app has not read are lost. A status
// such as 404 is not an error: it is the status of a response.
// typedef void ErrorCallback(int32_t error);
pub struct CobaltFetchErrorCallback {
    pub(crate) id: u32,
}

impl CobaltFetchErrorCallback {
    pub fn new(f: impl FnMut(i32) + 'static) -> CobaltFetchErrorCallback {
        fetch_glue::new_cobalt_fetch_error_callback(f)
    }
}

// Imports: app code calls these.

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
#[inline]
pub fn cobalt_fetch_start(
    request: &CobaltFetchRequest<'_>,
    response_callback: &CobaltFetchResponseCallback,
    readable_callback: &CobaltFetchReadableCallback,
    error_callback: &CobaltFetchErrorCallback,
    error_message: &mut CobaltRuntimeErrorMessage,
) -> CobaltRuntimeHandle {
    fetch_glue::cobalt_fetch_start(
        request,
        response_callback,
        readable_callback,
        error_callback,
        error_message,
    )
}

// Copies bytes of the body that have come into `data`, from its start. The
// result is how many: at most the count of `data`. It is 0 if no byte has
// come that was not read: the ReadableCallback runs when one has. It is
// READ_END when the body has ended, and READ_ERROR when the request has an
// error. With a count of 0 the result is 0, whatever has come, and nothing
// changes: the ReadableCallback does not run because of it. Bytes that are
// not read stay with the host, which takes no more from the network than it
// has room for.
// MODULE_IMPORT int32_t read(Handle request, ARRAY(uint8_t)* data);
#[inline]
pub fn cobalt_fetch_read(request: CobaltRuntimeHandle, data: &mut [u8]) -> i32 {
    fetch_glue::cobalt_fetch_read(request, data)
}

// Ends a request: its callbacks do not run again, and the handle is not one
// of a request any more. The app closes every request, also one that has
// ended or has an error. A callback of a request can close that request.
// MODULE_IMPORT void close(Handle request);
#[inline]
pub fn cobalt_fetch_close(request: CobaltRuntimeHandle) {
    fetch_glue::cobalt_fetch_close(request)
}
