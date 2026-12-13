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

// The page of the Wasm fetch demo. It starts the worker that runs the app
// (worker.js), and shows what the worker says. The page is loaded from the
// server of the demo (server.py), which is also at the next port: that is
// the other origin of the requests of the app.

'use strict';

const statusElement = document.getElementById('status');
const logElement = document.getElementById('log');

// The longest that a case of the app takes is a few seconds. If the page
// hears nothing for this long, the app has stopped: Cobalt ends a guest that
// traps in a callback, and tells no one.
const SILENCE_LIMIT_MS = 30000;

let finished = false;
let silenceTimer = 0;

function log(text) {
  logElement.textContent += text + '\n';
  // For the log of Cobalt.
  console.log('wasm-fetch-demo: ' + text);
}

// The demo is over: the first call says how it went. The title of the page
// says it too, for a script that runs the demo.
function finish(ok) {
  if (finished) {
    return;
  }
  finished = true;
  clearTimeout(silenceTimer);
  statusElement.textContent = ok ? 'PASS' : 'FAIL';
  statusElement.className = ok ? 'pass' : 'fail';
  document.title = ok ? 'PASS' : 'FAIL';
  console.log('wasm-fetch-demo: ' + (ok ? 'PASS' : 'FAIL'));
}

// Starts to wait for the next word of the app.
function waitForTheApp() {
  clearTimeout(silenceTimer);
  if (!finished) {
    silenceTimer = setTimeout(() => {
      log(`the app has said nothing for ${SILENCE_LIMIT_MS / 1000} s`);
      finish(false);
    }, SILENCE_LIMIT_MS);
  }
}

// A cookie of the page: a request of the app that has credentials carries
// it, as a request of fetch() of the page does. A cookie has no port, so the
// other origin of the server gets it too.
document.cookie = 'wasm_fetch_demo=yes; path=/';

// The origin of the page, the other origin of the server, and an origin
// where no server is: the port after the two of the server.
function originAt(port) {
  return `${location.protocol}//${location.hostname}:${port}`;
}
const same = location.origin;
const cross = originAt(Number(location.port) + 1);
const nowhere = originAt(Number(location.port) + 2);

statusElement.textContent = 'Running';
const worker = new Worker('worker.js');
worker.onmessage = (event) => {
  waitForTheApp();
  if (event.data.type === 'log') {
    log(event.data.text);
  } else if (event.data.type === 'done') {
    finish(event.data.ok);
  }
};
worker.onerror = (event) => {
  log('the worker has an error: ' + event.message);
  finish(false);
};
worker.postMessage(
    {type: 'start', wasmUrl: 'fetch_demo.wasm', same, cross, nowhere});
waitForTheApp();
