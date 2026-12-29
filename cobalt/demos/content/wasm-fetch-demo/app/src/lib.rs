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

//! The app of the Wasm fetch demo: a guest module of the Cobalt Wasm IDL
//! that makes requests with the interface fetch, to the server of the demo
//! (server.py), and checks what comes back.
//!
//! The page drives it: worker.js instantiates the module, and calls the
//! exports of this file. The app tells the page what happens with the two
//! imports of the namespace "demo", which worker.js gives.
//!
//!   demo_alloc(size)     makes a buffer for a text, and gives its address
//!   demo_run(buffer)     runs the cases. The page has put three origins
//!                        in the buffer, on three lines: the two of the
//!                        server, which are the one of the page and another
//!                        one, and one where no server is
//!
//!   demo.log(text, size) a line of text for the page to show
//!   demo.done(ok)        the cases are over: 1 if every one passed

use std::cell::{Cell, RefCell};
use std::rc::Rc;
use std::sync::Once;

use cobalt_wasm::fetch::{
    cobalt_fetch_close, cobalt_fetch_read, cobalt_fetch_start, CobaltFetchCache,
    CobaltFetchCredentials, CobaltFetchErrorCallback, CobaltFetchHeader, CobaltFetchMethod,
    CobaltFetchPriority, CobaltFetchReadableCallback, CobaltFetchReferrerPolicy,
    CobaltFetchRequest, CobaltFetchResponseCallback, COBALT_FETCH_READ_END,
};
use cobalt_wasm::runtime::{
    CobaltRuntimeErrorMessage, CobaltRuntimeHandle, COBALT_RUNTIME_ERROR_MESSAGE_SIZE,
};
use cobalt_wasm::system::{cobalt_system_set_timer, CobaltSystemTimerCallback};

#[link(wasm_import_module = "demo")]
extern "C" {
    #[link_name = "log"]
    fn demo_log(text: *const u8, size: usize);
    #[link_name = "done"]
    fn demo_done(ok: u32);
}

/// Shows a line of text on the page.
fn log(text: &str) {
    // SAFETY: the page reads `size` bytes at `text`, which are those of the
    // string, during the call.
    unsafe { demo_log(text.as_ptr(), text.len()) }
}

/// Tells the page that the cases are over, and whether every one passed.
fn done(ok: bool) {
    // SAFETY: the import takes a number.
    unsafe { demo_done(ok as u32) }
}

/// The byte at `index` of a body of the server: /api/bytes sends these, and
/// the app sends them to /api/echo.
fn pattern(index: usize) -> u8 {
    (index.wrapping_mul(131) ^ (index >> 8)) as u8
}

fn pattern_bytes(size: usize) -> Vec<u8> {
    (0..size).map(pattern).collect()
}

/// The origins of the requests.
struct Config {
    /// The origin of the page.
    same: String,
    /// Another origin: the same server, on another port.
    cross: String,
    /// An origin where no server is.
    nowhere: String,
}

/// What a case asks for.
struct Ask {
    url: String,
    method: CobaltFetchMethod,
    headers: Vec<(&'static str, String)>,
    body: Vec<u8>,
    credentials: CobaltFetchCredentials,
    cache: CobaltFetchCache,
    priority: CobaltFetchPriority,
    referrer_policy: CobaltFetchReferrerPolicy,
    /// The size of the buffer of each read().
    read_size: usize,
    /// The case closes the request once it has read this many bytes, and
    /// then waits for what the request still tells: nothing, if all is well.
    close_after: Option<usize>,
}

impl Ask {
    fn get(url: String) -> Ask {
        Ask {
            url,
            method: CobaltFetchMethod::GET,
            headers: Vec::new(),
            body: Vec::new(),
            credentials: CobaltFetchCredentials::INCLUDE,
            cache: CobaltFetchCache::NO_STORE,
            priority: CobaltFetchPriority::AUTO,
            referrer_policy: CobaltFetchReferrerPolicy::DEFAULT,
            read_size: 16384,
            close_after: None,
        }
    }
}

/// What came of a request.
#[derive(Default)]
struct Outcome {
    /// start() gave a handle.
    started: bool,
    /// The status that the ResponseCallback got.
    status: Option<i32>,
    /// The headers that the ResponseCallback got, in its order.
    headers: Vec<(String, String)>,
    body: Vec<u8>,
    /// read() gave READ_END.
    ended: bool,
    /// The error that the ErrorCallback got.
    error: Option<i32>,
    /// read() gave READ_ERROR.
    read_error: bool,
    /// How many times the ReadableCallback ran.
    readable_calls: u32,
    /// The case closed the request before its end.
    closed_early: bool,
    /// How many callbacks of the request ran after it was over.
    late_calls: u32,
}

/// A request in progress.
struct State {
    handle: CobaltRuntimeHandle,
    read_size: usize,
    close_after: Option<usize>,
    outcome: Outcome,
    /// The request has ended, has an error or is closed.
    over: bool,
}

/// The request of the case that runs. It keeps the three callbacks of the
/// request: the host runs a callback for as long as the app has it.
struct Active {
    state: Rc<RefCell<State>>,
    _response_callback: CobaltFetchResponseCallback,
    _readable_callback: CobaltFetchReadableCallback,
    _error_callback: CobaltFetchErrorCallback,
}

/// What a callback of a request tells.
enum Told {
    /// The ResponseCallback, with the status and the headers.
    Response(i32, Vec<(String, String)>),
    /// The ReadableCallback.
    Readable,
    /// The ErrorCallback, with the error.
    Error(i32),
}

struct Case {
    name: &'static str,
    ask: fn(&Config) -> Ask,
    check: fn(&Outcome, &Config) -> Result<String, String>,
}

thread_local! {
    // The buffers of demo_alloc() that the page has not given back yet.
    static BUFFERS: RefCell<Vec<Vec<u8>>> = const { RefCell::new(Vec::new()) };
    static CONFIG: RefCell<Option<Config>> = const { RefCell::new(None) };
    static ACTIVE: RefCell<Option<Active>> = const { RefCell::new(None) };
    // The timer that ends a case which has closed its request, with its
    // callback.
    static TIMER: RefCell<Option<CobaltSystemTimerCallback>> = const { RefCell::new(None) };
    // The index of the case that runs, and how many cases have failed.
    static NEXT: Cell<usize> = const { Cell::new(0) };
    static FAILURES: Cell<u32> = const { Cell::new(0) };
}

// How long a case waits for a callback of a request that it has closed.
const LATE_CALLS_WAIT_MS: u32 = 500;

// What every export does first. A panic is a trap, which says nothing to the
// page: the hook sends the message, and says that the demo is over, before
// the module traps.
fn init() {
    static INIT: Once = Once::new();
    INIT.call_once(|| {
        std::panic::set_hook(Box::new(|info| {
            log(&format!("the app panicked: {info}"));
            done(false);
        }));
    });
}

/// Starts the request of a case. The outcome goes to finish_case().
fn start(ask: Ask) {
    let state = Rc::new(RefCell::new(State {
        handle: 0,
        read_size: ask.read_size,
        close_after: ask.close_after,
        outcome: Outcome::default(),
        over: false,
    }));
    // The three callbacks share the state of the request.
    let response_callback = {
        let state = state.clone();
        CobaltFetchResponseCallback::new(move |status, headers| {
            // The headers are those of the host during the callback only:
            // the app copies what it keeps.
            let headers = headers
                .iter()
                .map(|header| (header.name.to_string(), header.value.to_string()))
                .collect();
            on_told(&state, Told::Response(status, headers))
        })
    };
    let readable_callback = {
        let state = state.clone();
        CobaltFetchReadableCallback::new(move || on_told(&state, Told::Readable))
    };
    let error_callback = {
        let state = state.clone();
        CobaltFetchErrorCallback::new(move |error| on_told(&state, Told::Error(error)))
    };
    let headers: Vec<CobaltFetchHeader<'_>> =
        ask.headers.iter().map(|(name, value)| CobaltFetchHeader { name, value }).collect();
    let request = CobaltFetchRequest {
        url: &ask.url,
        method: ask.method,
        headers: &headers,
        body: &ask.body,
        credentials: ask.credentials,
        cache: ask.cache,
        priority: ask.priority,
        referrer_policy: ask.referrer_policy,
    };
    let mut error_message: CobaltRuntimeErrorMessage =
        [0; COBALT_RUNTIME_ERROR_MESSAGE_SIZE as usize];
    let handle = cobalt_fetch_start(
        &request,
        &response_callback,
        &readable_callback,
        &error_callback,
        &mut error_message,
    );
    if handle == 0 {
        // The host has refused the request, and says why: the text ends with
        // a 0 byte. No callback ever runs.
        let size = error_message.iter().position(|byte| *byte == 0).unwrap_or(0);
        let text = String::from_utf8_lossy(&error_message[..size]);
        log(&format!("start() gave no request: {text}"));
        finish_case(Outcome::default());
        return;
    }
    {
        let mut state = state.borrow_mut();
        state.handle = handle;
        state.outcome.started = true;
    }
    // No callback has run yet: none does before start() returns.
    ACTIVE.with(|active| {
        *active.borrow_mut() = Some(Active {
            state,
            _response_callback: response_callback,
            _readable_callback: readable_callback,
            _error_callback: error_callback,
        })
    });
}

/// What the three callbacks of a request do.
fn on_told(state: &Rc<RefCell<State>>, told: Told) {
    let mut finished = false;
    let mut closed = false;
    {
        let mut state = state.borrow_mut();
        let state = &mut *state;
        if state.over {
            state.outcome.late_calls += 1;
            return;
        }
        match told {
            Told::Response(status, headers) => {
                state.outcome.status = Some(status);
                state.outcome.headers = headers;
            }
            Told::Readable => {
                state.outcome.readable_calls += 1;
                let mut buffer = vec![0u8; state.read_size];
                // Until read() gives 0: after that the ReadableCallback
                // runs when there is something again. It can also run when
                // there is nothing, and the first read() then gives 0.
                loop {
                    let result = cobalt_fetch_read(state.handle, &mut buffer);
                    if result > 0 {
                        state.outcome.body.extend_from_slice(&buffer[..result as usize]);
                        if state.close_after.is_some_and(|size| state.outcome.body.len() >= size) {
                            closed = true;
                            break;
                        }
                    } else if result == 0 {
                        break;
                    } else if result == COBALT_FETCH_READ_END {
                        state.outcome.ended = true;
                        finished = true;
                        break;
                    } else {
                        // READ_ERROR: the request has an error. The case is
                        // over when the ErrorCallback has run, as it always
                        // does: it has the number of the error.
                        state.outcome.read_error = true;
                        break;
                    }
                }
            }
            Told::Error(error) => {
                state.outcome.error = Some(error);
                finished = true;
            }
        }
        if closed {
            // Closed inside a callback of its own. The app keeps the
            // callbacks for a while: nothing may run them any more.
            cobalt_fetch_close(state.handle);
            state.outcome.closed_early = true;
            state.over = true;
        }
    }
    if closed {
        let timer = CobaltSystemTimerCallback::new(|| {
            TIMER.with(|timer| timer.borrow_mut().take());
            finish_active();
        });
        cobalt_system_set_timer(LATE_CALLS_WAIT_MS, false, &timer);
        TIMER.with(|slot| *slot.borrow_mut() = Some(timer));
    } else if finished {
        finish_active();
    }
}

/// The request of the case is over: closes it, and gives its outcome to
/// finish_case().
fn finish_active() {
    let Some(active) = ACTIVE.with(|active| active.borrow_mut().take()) else {
        return;
    };
    let outcome = {
        let mut state = active.state.borrow_mut();
        if !state.over {
            // The app closes every request, also one that has ended or has an
            // error.
            cobalt_fetch_close(state.handle);
            state.over = true;
        }
        std::mem::take(&mut state.outcome)
    };
    // The callback of the request goes here. It can be the one that is
    // running: the binding keeps what it runs until it returns.
    drop(active);
    finish_case(outcome);
}

/// Checks the outcome of the case that ran, and runs the next one.
fn finish_case(outcome: Outcome) {
    let index = NEXT.get();
    let case = &CASES[index];
    let result = CONFIG.with(|config| {
        let config = config.borrow();
        // Of every case: the headers of its response, if it has one.
        expect_response_headers(&outcome).and_then(|()| {
            (case.check)(&outcome, config.as_ref().expect("demo_run() has set the config"))
        })
    });
    match result {
        Ok(text) => log(&format!("ok: {}: {text}", case.name)),
        Err(text) => {
            FAILURES.set(FAILURES.get() + 1);
            log(&format!("NOT OK: {}: {text}", case.name));
            log(&format!("  {}", describe(&outcome)));
        }
    }
    NEXT.set(index + 1);
    run_next();
}

fn run_next() {
    let index = NEXT.get();
    if index >= CASES.len() {
        let failures = FAILURES.get();
        log(&format!("{} cases, {failures} of them failed", CASES.len()));
        done(failures == 0);
        return;
    }
    let ask = CONFIG.with(|config| {
        let config = config.borrow();
        (CASES[index].ask)(config.as_ref().expect("demo_run() has set the config"))
    });
    start(ask);
}

/// An outcome, for the log of a case that failed.
fn describe(outcome: &Outcome) -> String {
    format!(
        "started {}, status {:?}, headers {:?}, {} bytes, ended {}, ErrorCallback {:?}, \
         READ_ERROR {}, ReadableCallback {} times, closed early {}, {} late callbacks",
        outcome.started,
        outcome.status,
        outcome.headers,
        outcome.body.len(),
        outcome.ended,
        outcome.error,
        outcome.read_error,
        outcome.readable_calls,
        outcome.closed_early,
        outcome.late_calls
    )
}

// What the checks ask of an outcome.

fn expect(condition: bool, text: &str) -> Result<(), String> {
    if condition {
        Ok(())
    } else {
        Err(text.to_string())
    }
}

/// The request ran to the end of its body, with the status `status`.
fn expect_complete(outcome: &Outcome, status: i32) -> Result<(), String> {
    expect(outcome.started, "start() gave 0")?;
    expect(outcome.status == Some(status), "another status")?;
    expect(outcome.ended, "read() did not give READ_END")?;
    expect(outcome.error.is_none() && !outcome.read_error, "the request has an error")?;
    expect(outcome.late_calls == 0, "a callback after the end")
}

fn expect_pattern(outcome: &Outcome, size: usize) -> Result<(), String> {
    expect(outcome.body.len() == size, "the body has another size")?;
    expect(
        outcome.body.iter().enumerate().all(|(index, byte)| *byte == pattern(index)),
        "the body has other bytes",
    )
}

/// The value that the ResponseCallback got for the header `name`, or None
/// if the response has no such header that the app can read. A name is as
/// the server sent it: it is compared without regard to case.
fn header<'a>(outcome: &'a Outcome, name: &str) -> Option<&'a str> {
    outcome
        .headers
        .iter()
        .find(|(header_name, _)| header_name.eq_ignore_ascii_case(name))
        .map(|(_, value)| value.as_str())
}

/// The headers that the ResponseCallback got are as fetch.widl says: each
/// name is there once, without regard to case.
fn expect_response_headers(outcome: &Outcome) -> Result<(), String> {
    let list = &outcome.headers;
    expect(
        list.iter().all(|(name, _)| !name.is_empty()),
        "the ResponseCallback got a header with no name",
    )?;
    expect(
        list.iter().enumerate().all(|(index, (name, _))| {
            list[..index].iter().all(|(other, _)| !other.eq_ignore_ascii_case(name))
        }),
        "the ResponseCallback got the name of a header twice",
    )
}

fn expect_refused(outcome: &Outcome) -> Result<String, String> {
    expect(!outcome.started, "start() gave a handle")?;
    Ok("start() gave 0".into())
}

const COOKIE: &str = "wasm_fetch_demo=yes";

static CASES: &[Case] = &[
    Case {
        name: "a body of 300,000 bytes that comes in pieces, read 1,000 bytes at a time",
        ask: |config| {
            let mut ask =
                Ask::get(format!("{}/api/bytes?size=300000&chunk=20000&delay_ms=5", config.same));
            ask.read_size = 1000;
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect_pattern(outcome, 300000)?;
            expect(header(outcome, "content-length") == Some("300000"), "another Content-Length")?;
            expect(
                header(outcome, "content-type") == Some("application/octet-stream"),
                "another Content-Type",
            )?;
            expect(
                outcome.readable_calls >= 2,
                "the ReadableCallback ran once for a body in pieces",
            )?;
            Ok(format!("the ReadableCallback ran {} times", outcome.readable_calls))
        },
    },
    Case {
        name: "a chunked body of 100,000 bytes, read into a large buffer",
        ask: |config| {
            let mut ask = Ask::get(format!(
                "{}/api/bytes?size=100000&chunk=7000&delay_ms=2&chunked=1",
                config.same
            ));
            ask.read_size = 65536;
            ask.priority = CobaltFetchPriority::HIGH;
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect_pattern(outcome, 100000)?;
            expect(
                header(outcome, "content-length").is_none(),
                "a chunked response has a Content-Length",
            )?;
            Ok(format!("the ReadableCallback ran {} times", outcome.readable_calls))
        },
    },
    Case {
        name: "a POST with a body, a header and the cookie of the page",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.method = CobaltFetchMethod::POST;
            ask.body = pattern_bytes(5000);
            ask.headers = vec![
                ("X-Demo-Header", "  hello wasm ".to_string()),
                ("Content-Type", "application/x-demo".to_string()),
            ];
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect_pattern(outcome, 5000)?;
            expect(header(outcome, "x-echo-method") == Some("POST"), "another method")?;
            // Without the white space around it, as Headers of script.
            expect(
                header(outcome, "x-echo-custom") == Some("hello wasm"),
                "another X-Demo-Header",
            )?;
            expect(
                header(outcome, "x-echo-content-type") == Some("application/x-demo"),
                "another Content-Type",
            )?;
            expect(
                header(outcome, "x-echo-cookie").is_some_and(|cookie| cookie.contains(COOKIE)),
                "the request had no cookie of the page",
            )?;
            Ok("the server got the body, the header and the cookie".into())
        },
    },
    Case {
        name: "a header with an empty value",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.headers = vec![("X-Demo-Header", String::new())];
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            // X-Echo-Custom is empty also if the request has no X-Demo-Header.
            expect(
                header(outcome, "x-echo-has-custom") == Some("yes"),
                "the request had no X-Demo-Header",
            )?;
            expect(header(outcome, "x-echo-custom") == Some(""), "another X-Demo-Header")?;
            Ok("the server got the header, with no value".into())
        },
    },
    Case {
        name: "a PUT with a body",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.method = CobaltFetchMethod::PUT;
            ask.body = pattern_bytes(10);
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect_pattern(outcome, 10)?;
            expect(header(outcome, "x-echo-method") == Some("PUT"), "another method")?;
            Ok("the server got a PUT".into())
        },
    },
    Case {
        name: "credentials OMIT: no cookie",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.credentials = CobaltFetchCredentials::OMIT;
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect(header(outcome, "x-echo-cookie") == Some(""), "the request had a cookie")?;
            Ok("the server got no cookie".into())
        },
    },
    Case {
        name: "the status 404, with its body",
        ask: |config| Ask::get(format!("{}/api/status?code=404", config.same)),
        check: |outcome, _| {
            expect_complete(outcome, 404)?;
            expect(outcome.body == b"status 404", "another body")?;
            Ok("the ResponseCallback got 404".into())
        },
    },
    Case {
        name: "a response with no body: 204",
        ask: |config| Ask::get(format!("{}/api/empty", config.same)),
        check: |outcome, _| {
            expect_complete(outcome, 204)?;
            expect(outcome.body.is_empty(), "a body")?;
            expect(outcome.readable_calls >= 1, "the ReadableCallback did not run")?;
            Ok("the ReadableCallback, and then READ_END".into())
        },
    },
    Case {
        name: "a HEAD",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/bytes?size=1000", config.same));
            ask.method = CobaltFetchMethod::HEAD;
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect(outcome.body.is_empty(), "a body")?;
            expect(header(outcome, "content-length") == Some("1000"), "another Content-Length")?;
            Ok("the headers, and no body".into())
        },
    },
    Case {
        name: "a redirect is followed",
        ask: |config| Ask::get(format!("{}/api/redirect?to=/api/status%3Fcode%3D200", config.same)),
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect(outcome.body == b"status 200", "another body")?;
            Ok("the status 200, of the URL that the redirect names".into())
        },
    },
    Case {
        name: "another origin that allows the page: CORS",
        ask: |config| Ask::get(format!("{}/api/echo?cors=1", config.cross)),
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect(
                header(outcome, "x-echo-method") == Some("GET"),
                "a header that the server exposes is not read",
            )?;
            // Not the other headers that the server sends.
            expect(
                header(outcome, "x-secret").is_none()
                    && header(outcome, "access-control-allow-origin").is_none(),
                "a header that the server does not expose is read",
            )?;
            expect(header(outcome, "content-type").is_some(), "Content-Type is not read")?;
            expect(
                header(outcome, "x-echo-cookie").is_some_and(|cookie| cookie.contains(COOKIE)),
                "the request had no cookie",
            )?;
            Ok("the body, and the headers that script could read".into())
        },
    },
    Case {
        name: "another origin, with a header that needs a preflight",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo?cors=1", config.cross));
            ask.method = CobaltFetchMethod::POST;
            ask.body = pattern_bytes(300);
            ask.headers = vec![("X-Demo-Header", "preflight".to_string())];
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect_pattern(outcome, 300)?;
            expect(header(outcome, "x-echo-custom") == Some("preflight"), "another X-Demo-Header")?;
            Ok("the server got the header".into())
        },
    },
    Case {
        name: "another origin that does not allow the page: the request fails",
        ask: |config| Ask::get(format!("{}/api/echo", config.cross)),
        check: |outcome, _| {
            expect(outcome.started, "start() gave 0")?;
            expect(outcome.status.is_none(), "the ResponseCallback ran")?;
            expect(outcome.body.is_empty(), "bytes of the body were read")?;
            let error = outcome.error.ok_or("the ErrorCallback did not run")?;
            expect(error < 0, "the error is not a negative number")?;
            Ok(format!("the ErrorCallback got {error}"))
        },
    },
    Case {
        name: "a server that is not there: the request fails",
        ask: |config| Ask::get(format!("{}/", config.nowhere)),
        check: |outcome, _| {
            expect(outcome.started, "start() gave 0")?;
            expect(outcome.status.is_none(), "the ResponseCallback ran")?;
            let error = outcome.error.ok_or("the ErrorCallback did not run")?;
            expect(error < 0, "the error is not a negative number")?;
            Ok(format!("the ErrorCallback got {error}"))
        },
    },
    Case {
        name: "a connection that the server closes in the middle of the body",
        ask: |config| Ask::get(format!("{}/api/truncated", config.same)),
        check: |outcome, _| {
            expect(outcome.status == Some(200), "another status")?;
            expect(!outcome.ended, "read() gave READ_END")?;
            expect(outcome.body.len() <= 1000, "more bytes than the server sent")?;
            // The ErrorCallback always runs, also if a read() has given
            // READ_ERROR before it.
            let error = outcome.error.ok_or("the ErrorCallback did not run")?;
            expect(error < 0, "the error is not a negative number")?;
            Ok(format!(
                "{} bytes, and then {}the ErrorCallback got {error}",
                outcome.body.len(),
                if outcome.read_error { "READ_ERROR, and " } else { "" }
            ))
        },
    },
    Case {
        name: "a header that script can't set is refused",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.headers = vec![("Cookie", "a=b".to_string())];
            ask
        },
        check: |outcome, _| expect_refused(outcome),
    },
    Case {
        name: "a header whose name is not a name is refused",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.headers = vec![("X Demo", "a".to_string())];
            ask
        },
        check: |outcome, _| expect_refused(outcome),
    },
    Case {
        name: "a URL that is not of http is refused",
        ask: |_| Ask::get("ftp://127.0.0.1/file".to_string()),
        check: |outcome, _| expect_refused(outcome),
    },
    Case {
        name: "a URL that is not absolute is refused",
        ask: |_| Ask::get("/api/echo".to_string()),
        check: |outcome, _| expect_refused(outcome),
    },
    Case {
        name: "a GET with a body is refused",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.body = pattern_bytes(4);
            ask
        },
        check: |outcome, _| expect_refused(outcome),
    },
    Case {
        name: "the referrer policy NO_REFERRER: no Referer",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.referrer_policy = CobaltFetchReferrerPolicy::NO_REFERRER;
            ask
        },
        check: |outcome, _| {
            expect_complete(outcome, 200)?;
            expect(header(outcome, "x-echo-referer") == Some(""), "the request had a Referer")?;
            Ok("the server got no Referer".into())
        },
    },
    Case {
        name: "the referrer policy ORIGIN: the origin of the app",
        ask: |config| {
            let mut ask = Ask::get(format!("{}/api/echo", config.same));
            ask.referrer_policy = CobaltFetchReferrerPolicy::ORIGIN;
            ask
        },
        check: |outcome, config| {
            expect_complete(outcome, 200)?;
            let origin = format!("{}/", config.same);
            expect(header(outcome, "x-echo-referer") == Some(origin.as_str()), "another Referer")?;
            Ok(format!("the server got the Referer {origin}"))
        },
    },
    Case {
        name: "the referrer policy DEFAULT",
        ask: |config| Ask::get(format!("{}/api/echo", config.same)),
        check: |outcome, config| {
            expect_complete(outcome, 200)?;
            let referer = header(outcome, "x-echo-referer").unwrap_or("");
            // The referrer of the app is the URL of its worker.
            expect(referer.starts_with(config.same.as_str()), "another Referer")?;
            Ok(format!("the server got the Referer {referer}"))
        },
    },
    Case {
        name: "a request that the app closes in the middle of the body",
        ask: |config| {
            let mut ask =
                Ask::get(format!("{}/api/bytes?size=2000000&chunk=10000&delay_ms=20", config.same));
            ask.close_after = Some(30000);
            ask
        },
        check: |outcome, _| {
            expect(outcome.closed_early, "the request was not closed")?;
            expect(outcome.body.len() < 2000000, "the whole body came")?;
            expect(outcome.late_calls == 0, "a callback after close()")?;
            Ok(format!("closed after {} bytes, and no callback ran after that", outcome.body.len()))
        },
    },
];

/// Makes a buffer of `size` bytes in the memory of the app, for the page to
/// copy a text into. The result is its address, or 0 if there is no memory
/// for it. The buffer is the app's until demo_run() takes it.
#[no_mangle]
pub extern "C" fn demo_alloc(size: usize) -> *mut u8 {
    init();
    let mut buffer = Vec::new();
    if size == 0 || buffer.try_reserve_exact(size).is_err() {
        return std::ptr::null_mut();
    }
    buffer.resize(size, 0);
    let address = buffer.as_mut_ptr();
    BUFFERS.with(|buffers| buffers.borrow_mut().push(buffer));
    address
}

/// Runs the cases. `buffer` is a buffer of demo_alloc() that the page has
/// copied a text of three lines into: the origin of the page, the other
/// origin of the server, and an origin where no server is. The buffer is gone
/// after the call. The result is 1
/// if the cases have started: the app then tells each with demo.log(), and
/// the end with demo.done(). The result is 0 if they can't start: a line of
/// the log says why, and demo.done() is not called.
#[no_mangle]
pub extern "C" fn demo_run(buffer: *const u8) -> u32 {
    init();
    // The buffer is found by its address, so the app reads no memory at an
    // address that the page made up.
    let bytes = BUFFERS.with(|buffers| {
        let mut buffers = buffers.borrow_mut();
        let index = buffers.iter().position(|bytes| bytes.as_ptr() == buffer)?;
        Some(buffers.swap_remove(index))
    });
    let Some(text) = bytes.and_then(|bytes| String::from_utf8(bytes).ok()) else {
        log("the address is not that of a buffer of demo_alloc() with a text");
        return 0;
    };
    let mut lines = text.lines();
    let (Some(same), Some(cross), Some(nowhere)) = (lines.next(), lines.next(), lines.next())
    else {
        log("the text has not three lines");
        return 0;
    };
    log(&format!("the origin of the page is {same}, and the other origin is {cross}"));
    CONFIG.with(|config| {
        *config.borrow_mut() = Some(Config {
            same: same.to_string(),
            cross: cross.to_string(),
            nowhere: nowhere.to_string(),
        })
    });
    NEXT.set(0);
    FAILURES.set(0);
    run_next();
    1
}
