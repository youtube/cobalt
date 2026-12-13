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

// The worker of the Wasm fetch demo. A guest module of the Cobalt Wasm IDL
// runs in a dedicated worker: only there is CobaltWebAssembly. The page
// (main.js) sends one message {type: 'start', wasmUrl, same, cross, nowhere},
// with the URL of the module, the two origins of the server of the demo, which
// are the one of the page and another one, and an origin where no server is.
// The worker answers with messages {type: 'log', text} and, once,
// {type: 'done', ok}.

'use strict';

// The instance of the app. The worker keeps it: Cobalt ends an instance that
// script has let go.
let instance = null;

function log(text) {
  postMessage({type: 'log', text});
}

// Tells the page that the demo is over: once, whoever says it first. A panic
// of the app in one of its exports says it, and then the export throws.
let isDone = false;
function done(ok) {
  if (!isDone) {
    isDone = true;
    postMessage({type: 'done', ok});
  }
}

// The text of `size` bytes at `address` of the app's memory. The buffer of
// the memory is read each time: it is another one after the memory has grown.
function textAt(address, size) {
  const bytes = new Uint8Array(instance.exports.memory.buffer, address, size);
  return new TextDecoder().decode(bytes);
}

// The imports of the app that are not Cobalt's: the namespace "demo" of
// app/src/lib.rs.
const demoImports = {
  log: (address, size) => log(textAt(address, size)),
  done: (ok) => done(ok !== 0),
};

async function run({wasmUrl, same, cross, nowhere}) {
  if (typeof CobaltWebAssembly === 'undefined') {
    throw new Error(
        'CobaltWebAssembly is not defined: the demo needs a Cobalt that has ' +
        'the Cobalt Wasm IDL, and a page of https or of localhost');
  }
  const {major, minor} = CobaltWebAssembly.abiVersion;
  log(`the Cobalt Wasm ABI of the host is ${major}.${minor}`);

  const response = await fetch(wasmUrl);
  if (!response.ok) {
    throw new Error(`can't load ${wasmUrl}: HTTP status ${response.status}`);
  }
  const wasm = await response.arrayBuffer();
  const result = await CobaltWebAssembly.instantiate(wasm, {demo: demoImports});
  instance = result.instance;
  const app = instance.exports;

  // The three origins, on three lines, in a buffer of the app.
  const text = new TextEncoder().encode(`${same}\n${cross}\n${nowhere}\n`);
  const buffer = app.demo_alloc(text.byteLength);
  if (buffer === 0) {
    throw new Error(`the app has no memory for ${text.byteLength} bytes`);
  }
  new Uint8Array(app.memory.buffer, buffer, text.byteLength).set(text);
  if (!app.demo_run(buffer)) {
    throw new Error('the app could not start its cases');
  }
  // The cases go on in callbacks that Cobalt runs: those of the requests of
  // the app. The app calls done() at their end.
}

// An export that throws has trapped. Cobalt does not know it, and would go on
// running the callbacks of an app that stopped halfway: the worker ends, and
// the instance with it.
function fail(error) {
  log(String(error));
  done(false);
  close();
}

onmessage = (event) => {
  if (event.data.type === 'start') {
    run(event.data).catch(fail);
  }
};
