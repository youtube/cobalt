# Wasm fetch demo

A guest module of the Cobalt Wasm IDL (`cobalt/wasm`) that makes requests with
the interface `fetch`, to a server of the demo, and checks what comes back. The
demo runs the Rust guest binding, the host code of `fetch.widl` and the fetch
backend of Blink together, with a real network stack between the app and the
server.

## Files

| File | What it is |
| --- | --- |
| `index.html`, `main.js` | The page. It starts the worker, and shows what the app says. |
| `worker.js` | Loads the module, instantiates it with `CobaltWebAssembly.instantiate()`, and calls the app. |
| `app/` | The app, in Rust: `lib.rs` has the cases, and what the page calls. |
| `binding/Cargo.toml` | Makes a Cargo package of the generated guest binding, `cobalt/wasm/gen/guest`, where it is. |
| `build_app.py` | Builds `app/` into `fetch_demo.wasm`, and checks the module against the IDL. |
| `fetch_demo.wasm` | The app, built. It is checked in. |
| `server.py` | The server: the files of the demo, and what the app asks for. |

## How to run

1.  Build Cobalt:

    ```sh
    autoninja -C out/linux-x64x11_devel cobalt
    ```

2.  Start the server of the demo. It listens on two ports of 127.0.0.1: 8000,
    where the page is, and 8001, which is the same server at another origin.

    ```sh
    cobalt/demos/content/wasm-fetch-demo/server.py
    ```

    A guest module runs only on a page of https or of localhost.

3.  Run Cobalt with the page:

    ```sh
    out/linux-x64x11_devel/cobalt --url="http://127.0.0.1:8000/index.html"
    ```

On a device, the server runs on the workstation, and the two ports of the
device are forwarded to it:

```sh
adb reverse tcp:8000 tcp:8000
adb reverse tcp:8001 tcp:8001
adb shell am start --esa commandLineArgs \
    '--url=http://127.0.0.1:8000/index.html' \
    dev.cobalt.coat/dev.cobalt.app.MainActivity
```

The page shows a line for each case, and `PASS` when every case is ok, or
`FAIL`. The same lines are in the log of Cobalt, each after
`wasm-fetch-demo:`:

```
the Cobalt Wasm ABI of the host is 0.1
the origin of the page is http://127.0.0.1:8000, and the other origin is http://127.0.0.1:8001
ok: a body of 300,000 bytes that comes in pieces, read 1,000 bytes at a time: the ReadableCallback ran 7 times
ok: a chunked body of 100,000 bytes, read into a large buffer: the ReadableCallback ran 3 times
ok: a POST with a body, a header and the cookie of the page: the server got the body, the header and the cookie
...
ok: a request that the app closes in the middle of the body: closed after 30000 bytes, and no callback ran after that
24 cases, 0 of them failed
PASS
```

A case that fails has a line `NOT OK`, with what the request gave. The page
also shows `FAIL` if the app says nothing for thirty seconds: Cobalt ends an
app that traps in a callback, and does not tell the page.

## What the cases cover

-   **The body.** A body that comes in pieces, with and without a
    `Content-Length`, read into a small and into a large buffer; a response
    with no body; a `HEAD`.
-   **The request.** `POST` and `PUT` with a body, a header of the app, a
    header with an empty value, the cookie of the page with the credentials
    `INCLUDE` and none with `OMIT`, the referrer policies `NO_REFERRER`,
    `ORIGIN` and `DEFAULT`.
-   **The response.** A status other than 200, a redirect, the headers of the
    response, which the `ResponseCallback` gets: every case checks that each
    name is there once, and reads a header without regard to the case of its
    name.
-   **Another origin.** A server that allows the page, with and without a
    preflight, and the headers that it exposes; a server that does not allow
    the page.
-   **Failures.** A server that is not there, a connection that closes in the
    middle of the body.
-   **What `start()` refuses.** A header that script can't set, a name that is
    not one of a header, a URL that is not of http or not absolute, a `GET`
    with a body.
-   **`close()`.** A request that the app closes in the middle of the body, in
    a callback of its own: no callback runs after that.

## How to build the app

```sh
cobalt/demos/content/wasm-fetch-demo/build_app.py
```

It builds `fetch_demo.wasm` with the Rust toolchain of the source tree, and
downloads nothing. Run it, and check the new module in, when `app/` or the
IDL files of `cobalt/wasm` change: the app is built with the binding of the
tree, and a module of another version of the IDL is not instantiated.
`build_app.py --check` says whether the module that is checked in fits the
IDL of the tree, without building.
