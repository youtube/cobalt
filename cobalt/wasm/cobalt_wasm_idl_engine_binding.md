# Cobalt Wasm IDL: Engine Binding

This document defines how the generated host code (Part IV of the Cobalt Wasm IDL specification) is connected to a WebAssembly engine, such as V8. It is for those who bring the binding to an engine. Host code and app code never deal with it.

| Part | Content |
|---|---|
| I. Overview | what connects the host binding to an engine, the path of a call, and the terms |
| II. The engine binding | the rules, which hold for every engine |
| III. The V8 binding | how the binding for V8 follows the rules, with examples |
| IV. Instantiation in Cobalt | how a page instantiates a guest module, and how long the instance lives |
| Appendices | example files, and the files and folders |

# Part I. Overview

## 1. The engine binding at a glance

- **E1.1** The code between the host binding (Part IV of the specification) and an engine has two parts, the *engine binding* and the *engine layer*. The engine binding is generated from the *binding description*:

| Piece | Content | Written by |
|---|---|---|
| binding description | the Wasm name, the Wasm types and the raw function of each import and export (chapter 3) | the IDL generator |
| engine binding | the import binding (chapter 5) and the export binding (chapter 6) | the engine generator of that engine, from the binding description |
| engine layer | the env class of an instance and instantiation (chapter 4), and whatever the engine binding of that engine is built on | hand, once for each engine |

- **E1.2** The host binding does not depend on the engine: the glue, the support code, host code and the binding description are the same for every engine. The engine binding and the engine layer differ from engine to engine. Appendix B lists their files for V8.
- **E1.3** A program is built with the engine layer and the engine binding of one engine: each raw export function is defined once (E6.1).

The engine binding and the glue of the host binding meet at the *raw functions* (16.8 of the specification), which `<interface>_raw.h` declares. The two directions differ in who defines the raw function.

**An import**, a call from the guest to the host. The glue defines the raw function, and the engine binding calls it:

```mermaid
flowchart LR
    guest["guest code"] --> engine["engine"]
    subgraph binding["engine binding (engine generator)"]
        import_fn["import binding function"]
    end
    subgraph glue["glue (IDL generator)"]
        raw["raw import function"]
    end
    engine --> import_fn --> raw --> host["the host's function (host code)"]
```

**An export**, a call from the host to the guest. The engine binding defines the raw function, and the glue calls it:

```mermaid
flowchart LR
    host["host code"]
    subgraph glue["glue (IDL generator)"]
        export_fn["the export's function"]
    end
    subgraph binding["engine binding (engine generator)"]
        raw["raw export function"]
    end
    host --> export_fn --> raw --> engine["engine"] --> guest["guest code"]
```

The raw function of the import `take` is the one that no generator defines: it is in the support code.

## 2. Terms
This document uses the terms of the specification (2.2 of the specification), among them *engine*, *IDL generator* and *engine generator*. It adds these:

| Term | Meaning |
|---|---|
| specification | the Cobalt Wasm IDL specification, `cobalt_wasm_idl_spec.md`. Its rules have names that start with `R`, such as R16.27. |
| V8 | the JavaScript and WebAssembly engine of Chromium, which runs the guest module in Cobalt. This document uses its C++ API, in which an import or an export is a JavaScript function (chapter 7). It does not use wee8, the build of V8 with the Wasm C API (`wasm.h`). |
| Blink | the rendering engine of Chromium. It runs V8 for a page or a worker, and has the code that instantiates a guest module (Part IV). |
| engine layer | the hand-written code for one engine (E1.1) |
| engine binding | the code that the engine generator writes for one engine (E1.1) |
| binding description | the file that lists every import and export for an engine generator (E3.1) |
| env class, env | the class of the engine layer that is derived from `WasmEnv`, and the object of it for one instance (E4.1) |
| fast function, slow function | the two functions that the import binding for V8 has for one import (chapters 7 and 10) |
| binding table | the generated header of the binding for V8 that lists the imports and the exports (chapter 8) |

# Part II. The engine binding

## 3. The binding description
- **E3.1** The IDL generator writes the *binding description*, the file `binding_description.json`. It is a JSON object with two members:

| Member | Content |
|---|---|
| `version` | the version of the format of the binding description, which is not the version of the ABI (R4.21) |
| `interfaces` | a list with one object for each interface that has an import or an export |

  An interface object has these members:

| Member | Content |
|---|---|
| `name` | the name of the interface, such as `player` |
| `namespace` | the Wasm namespace of its imports (R12.1), such as `cobalt_player` |
| `raw_header` | the file that declares its raw functions, as an `#include` line names it |
| `imports` | a list with one object for each import, in the order in which the interface declares them; `take` is an import of `runtime` (R4.24) |
| `exports` | the same for the exports; the run functions are exports of `runtime` (R4.25) |

  An import or export object has these members:

| Member | Content |
|---|---|
| `name` | its Wasm name: for an import the name in its namespace (R12.1), such as `create`; for an export the whole name (R13.1), such as `cobalt_runtime_run_vi` |
| `raw_function` | the name of its raw function (R16.27), which is in the namespace `cobalt::wasm::raw` |
| `params` | the Wasm types of its parameters, in order (R12.2, R13.9): a list of `"i32"`, `"i64"`, `"f32"` and `"f64"` |
| `results` | the Wasm type of its result (R11.9): a list with one type, or an empty list |
| `raw_params` | the names of the raw function's parameters after `env`, in order (R16.28): one for each entry of `params` |

- **E3.2** The binding description is all that an engine generator reads. It has no type of the IDL, so an engine binding depends on Wasm types only. An engine generator MUST refuse a binding description whose `version` it does not know. It builds no name from parts: it takes each Wasm name as the binding description has it, and where it needs a name for a function, it uses the name of the raw function.
- **E3.3** In the code of an engine binding, a Wasm parameter of a function has the name that the binding description gives it. Every other parameter and every local variable has a name that ends in an underscore, as in the glue (R16.33). The one exception is `env`, the first parameter of a raw export function (R16.27). No IDL name ends in an underscore (R5.1), so none of these names clashes with a parameter of the IDL.

## 4. The env and instantiation

### 4.1 The env

- **E4.1** The engine layer defines one class that is derived from `WasmEnv` (16.2 of the specification): the *env class*. There is one object of it, the *env*, for each instance. The `WasmEnv&` of a raw function is that object: the engine layer and the engine binding MAY cast it.
- **E4.2** The support code defines every member of `WasmEnv` (`cobalt/wasm/host/core/wasm_env.h`) but one, also its checks of data in the guest's memory, `GuestValue()` and the others (R12.9). The env class defines `GetGuestMemory()`: it tells where the guest's memory is now, how large it is, and whether it is *fixed*: a memory that can't grow, and so never moves. While the instance has no memory yet, it gives an empty memory that is not fixed. The env class can also define `OnFault()`, which the support code calls after a fault (E4.5): by default it does nothing.
- **E4.3** The engine layer creates the env on the instance's thread, with the task runner of that thread. The engine runs the instance on that thread, and everything that this document describes happens on it (R7.14).
- **E4.4** A view of the guest's memory is valid until the import that is running returns: the memory can grow, and move, whenever guest code runs (R14.1). So the support code calls `GetGuestMemory()` each time an import starts (E5.2), and each time the glue starts a payload in the guest's buffer (R16.38), until it has said once that the memory is fixed: it is then not called again. The checks look at what it last gave, and at no more than the part of it below 2 GiB (R14.1). Each time the support code has asked, it also tells the writer of payloads where the guest's buffer is now (`RefreshGuestMemory()`, R16.38 of the specification), so the writer is right also once the memory is fixed. Nothing else reads or writes the guest's memory outside an import.
- **E4.5** An instance becomes dead (chapter 15 of the specification) in one way: a fault. The engine layer or the engine binding calls `Fault()` of `WasmEnv`, on the instance's thread, with a message that says what happened (R15.1). Every `WasmEnvPtr` to the instance is null from then on (R16.6). `Fault()` can be called inside an import, and inside a call from host to guest: it calls nothing of the engine, and the resources of the instance are told later, in a task (R15.7). A task after that one calls `OnFault()` of the env class, with which the engine layer tells the page of the fault: no import and no call to the guest is in progress then. An instance does not become dead because the engine has collected it: the env class keeps it alive (E4.6).
- **E4.6** *The life of the env.* The env is created before its instance, exists for as long as the instance runs, and can outlive it:

| When | The env |
|---|---|
| before the engine instantiates the module (E4.7) | is created |
| the instantiation fails (E4.9) | is destroyed: host code never gets it |
| the instance runs | exists: every import and every call from host to guest uses it |
| the instance dies, by a fault (E4.5) | is dead, and still exists: no import of the instance runs any more, and no export is called |
| its owner destroys it | is destroyed, on the instance's thread. An instance that was not dead ends now (R15.7). |

  The death of the instance does not destroy the env: its owner decides when it is destroyed (chapter 15 for Cobalt). The env class MUST keep the instance alive in the engine for as long as the instance is not dead: nothing tells the env that the engine has collected an instance. It MAY keep it until the env is destroyed, as the env class for V8 does (chapter 9).

### 4.2 Instantiation

- **E4.7** To instantiate a guest module, the engine layer does these steps, in this order:
  1. It creates the env (E4.1).
  2. It has the engine instantiate the module, and gives it the binding functions of the import binding for the module's imports in the `cobalt_` namespaces. If the module has a start function, the engine runs it now.
  3. It looks up the module's memory, which is the export `memory` (R14.1), and the function of every export that the export binding lists (E6.1), and keeps them in the env. If one is missing, the instantiation fails (R14.6). It fails also if the memory is shared, or 2 GiB or larger (R14.1).
  4. The instance is *ready*: the guest may call its imports from now on (R14.7), and host code can call its exports.
- **E4.8** The exports are looked up once, in step 3. A raw export function looks nothing up by name (R16.30).
- **E4.9** If a step fails, the instantiation fails: the env is destroyed, and host code never gets it. The engine layer need not compare the Wasm types of the guest module's imports and exports with those of the IDL files (R14.6).
- **E4.10** A guest module does not call an import of a `cobalt_` namespace while it is instantiated (R14.7). The engine layer does not check this: such an import would run on an env that has no memory and no exports yet.
- **E4.11** How host code asks for an instance, which imports outside the `cobalt_` namespaces a guest module can have, and how long an instance lives, are not rules of this document (chapter 3 of the specification). Part IV describes them for Cobalt.

## 5. The import binding
- **E5.1** For each import of the binding description, the import binding has the *binding function* that the engine calls when the guest calls the import. An engine can need more than one function for an import (as V8 does: chapter 10). The import binding also has a table that lists the binding functions by Wasm namespace and name. The engine layer gives them to the engine when it instantiates a guest module (E4.7).
- **E5.2** A binding function does these steps:
  1. It finds the env of the instance whose guest code made the call: `WasmEnv::ForImport()` of the support code gives it. That is the env of the current thread whose instance is alive, `WasmEnv::Current()`: a thread has one at a time. If the memory of the instance is not fixed, `ForImport()` also asks where it is now (E4.4).
  2. If there is none, it does not call the raw function, and returns the zero value (R15.4, R15.5). There is none if the thread has no env, and once the instance is dead or the env is destroyed.
  3. Otherwise it calls the import's raw function (R16.29) with the env and the Wasm arguments, and returns its result.
- **E5.3** A binding function passes each Wasm value as it is, in the C++ type that R16.27 gives. It checks no value. The checks of the arguments of an import are in its raw function (R12.9).
- **E5.4** While a binding function runs, the engine is in the middle of a call that the guest made. A binding function, and what it calls, MUST NOT run guest code (R7.15). An engine can limit further what may run then (as V8 does: chapter 10).

*Example.* The binding function that V8 calls from the guest's compiled code for the import `set_timer` of `system`, from `cobalt/wasm/gen/v8/v8_import_binding.cc`, with comments added:

```cpp
uint32_t cobalt_system_set_timer(v8::Local<v8::Object> receiver_,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback) {
  WasmEnv* env_ = WasmEnv::ForImport();  // steps 1 and 2
  if (!env_) {
    return 0;  // the zero value
  }
  return raw::cobalt_system_set_timer(*env_, delay_ms, repeat, callback);  // step 3
}
```

`ForImport`, of the support code, finds the env, and gives null for an instance that is dead or gone. Chapter 10 shows the second function that V8 needs for this import.

## 6. The export binding
- **E6.1** For each export of the binding description, the export binding defines the export's raw function (R16.27, R16.30). The export binding also has a table of the export names, which the engine layer uses to look the exports up (E4.7).
- **E6.2** A raw export function does these steps:
  1. It takes what the engine layer has looked up for the export (E4.8).
  2. It calls the guest's export with the Wasm arguments, each as it is.
  3. If the instance is dead or gone when the call has returned, it returns the zero value, whatever the guest returned (R15.3). This covers a fault in an import that the guest called, and host code that shut the instance down or destroyed its env during the call. The raw function MUST NOT use the env after the call until it knows that the env still exists.
  4. If the guest trapped, or the engine could not make the call, it reports a fault (E4.5), and returns the zero value. If the engine ended the call because it stops the instance's thread, that is no bug of the guest: the raw function reports no fault, and returns the zero value. The instance ends when its env is destroyed.
  5. If the export has a result (R11.9), and what the guest returned is not of the Wasm type that the IDL files give the export, it reports a fault, and returns the zero value. An engine layer that checks the Wasm types when it instantiates a guest module (R14.6) need not look. For an export with no result, the raw function need not look at what the guest returned.
  6. Otherwise it returns the result of the guest's export, as it is.
- **E6.3** From the moment a raw export function is called to the moment it returns, only guest code runs, and the imports that it calls. In an engine that also runs scripts, the raw function MUST NOT run a script itself then, and MUST NOT let a pending microtask run: for the support code a call from host to guest is still in progress, and a script could start another one (R16.25). An import outside the `cobalt_` namespaces is not part of the engine binding (E4.11): what it runs when the guest calls it is up to whoever gave it.
- **E6.4** A raw export function has no check of its own before the call: it is called only for an instance that is not dead (R16.27) and that is ready (E4.7).

*Example.* The raw function of the export `run_vi` of `runtime`, from `cobalt/wasm/gen/v8/v8_export_binding.cc`, with comments added:

```cpp
void cobalt_runtime_run_vi(WasmEnv& env, uint32_t id, uint32_t a0) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_runtime_run_vi);  // step 1
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), id),
      ArgToV8(call_.isolate(), a0),
  };
  call_.Run(args_);  // steps 2 to 4
}
```

`ExportCall`, of the engine layer, takes the function that was looked up for the export. `Run` calls it, and reports a fault if the guest trapped. This export has no result, so steps 5 and 6 do nothing. Chapter 11 shows an export with a result.

# Part III. The V8 binding

This part shows the binding for V8: what V8 offers, the hand-written engine layer that the generated code is built on, and what the engine generator for V8 writes.

The examples are parts of the files of the source tree: the engine binding for V8, in `cobalt/wasm/gen/v8/`, and the binding description, `cobalt/wasm/gen/host/binding_description.json`. Both are generated from the IDL files of `cobalt/wasm/idl/` and two more example interfaces.

Each of the three generated C++ files starts with three comments: a licence comment, a comment that says that the engine generator for V8 has written the file, and how the file is made again, and a comment that says what the file is. Every example of generated code in this document is a part of a file, and starts after them.

## 7. What V8 offers

- **Imports.** V8 has no C++ function type for a Wasm import. An import is a JavaScript function with two C++ entry points: a *slow* one, which gets JavaScript values, and a *fast* one, which gets C++ values and which V8 calls straight from the guest's compiled code (chapter 10).
- **Exports.** An export is a JavaScript function too. C++ calls it with `v8::Function::Call`, with JavaScript values: an `i32` as a Number, an `i64` as a BigInt, an `f32` and an `f64` as a Number (chapter 11).
- **Instantiation.** V8 can compile a module from C++ (`v8::WasmModuleObject::Compile`), but has no C++ function that instantiates one. An embedder instantiates a module with a function of JavaScript: Blink calls `WebAssembly.instantiate` (chapter 13). The engine layer has the steps before and after that call (chapter 9).
- **Types.** V8 does not compare the Wasm type that a module declares for an import with the function it is given: any JavaScript function is accepted for any type, and the values are converted. It has no C++ function that tells the type of an import or an export. So this binding does not check the types.

## 8. Support Code

The engine layer for V8 is written by hand, in these files:

| File | Content |
|---|---|
| `cobalt/wasm/v8/v8_wasm_env.h`, `.cc` | `V8WasmEnv`, the env class, with the steps of an instantiation (`Create`, `AddImports`, `Attach`), and with `GetGuestMemory()` for the support code; `V8WasmEnv::ExportCall`, for the export binding |
| `cobalt/wasm/v8/v8_wasm_values.h` | how each Wasm type crosses: four overloaded functions for each direction |
| `v8/include/v8-wasm.h`, `v8/src/api/api.cc` | a patch for V8: `WasmMemoryObject::IsAtMaximum()`, which tells whether a memory can grow |

This engine layer has what every embedder of V8 needs. What Blink adds to it, so that a page can instantiate a guest module, is in Part IV.

*How each Wasm value crosses* (`v8_wasm_values.h`):

| Wasm type | C++ type (R16.27) | Argument of an export | Result of an export | Argument of an import, slow function | Result of an import, slow function |
|---|---|---|---|---|---|
| `i32` | `uint32_t` | `v8::Integer::NewFromUnsigned` | the Number, which V8 gives as a signed 32-bit integer, as 32 bits | `Uint32Value` | a Number |
| `i64` | `uint64_t` | `v8::BigInt::NewFromUnsigned` | `BigInt::Uint64Value` | `ToBigInt`, `Uint64Value` | a BigInt |
| `f32` | `float` | `v8::Number::New` | the Number, as a `float` | `NumberValue`, as a `float` | a Number |
| `f64` | `double` | `v8::Number::New` | the Number | `NumberValue` | a Number |

In the fast function of an import no value is converted: V8 passes the C++ types.

*The binding table* is the one generated file that the engine layer includes. It has the tables of E5.1 and E6.1, in the form that V8 needs:

| Name | What it is |
|---|---|
| `V8Import` | a struct for one import: its Wasm namespace, its name, and its two binding functions (chapter 10) |
| `GetV8Imports()` | every import, as a list of `V8Import`. `v8_import_binding.cc` defines it. |
| `V8Export` | an `enum class` with an enumerator for each export, which has the export's Wasm name, such as `V8Export::cobalt_runtime_run_vi`. Its value is the index of the export. |
| `kV8ExportNames` | the Wasm name of each export, at the index of the export |

The exports are in the order of the binding description. The engine layer looks each export up by its name, and keeps the function that it finds at the index of the export (chapter 9). A raw export function gets the function back with the enumerator of its export (chapter 11).

## 9. V8 WasmEnv

`V8WasmEnv` is the env class for V8. It defines `GetGuestMemory()`, and no other member of `WasmEnv` (E4.2). It has the steps of an instantiation (E4.7) as three functions, for an embedder that has V8 instantiate the module itself, as Blink does (chapter 13): `Create` makes the env, `AddImports` adds the import binding to the import object, and `Attach` takes the memory and the function of each export from the instance, and marks the instance ready. `Attach` looks each export up by its name, once, and keeps its function at the index of the export.

- **The instance.** The env keeps the instance alive: it holds the instance and the function of each export until it is destroyed (E4.6). So the guest lives as long as its env, whether or not script holds the instance. During a call from host to guest, the raw export function holds the function of the export too, so the instance stays alive to the end of the call, also if the env is destroyed during the call.
- **One instance for each thread.** A thread has one instance at a time: `Create` gives no env while the thread has one, also one whose instance is dead or whose instantiation is in progress. The support code has a thread-local pointer to the env of the thread whose instance is alive, `WasmEnv::Current()`: the env sets it when it is created, and clears it when its instance dies, or when it is destroyed. `WasmEnv::ForImport()` takes it. The function of an import has no data of its own, so it does not know which env it was made for: a function that is left of an instantiation that failed finds the env of a later instance of the thread. Script is not given such a function (chapter 13), and is trusted not to call one.
- **The memory.** A memory that is at its maximum size can't grow, and never moves. For such a memory `GetGuestMemory()` says that it is fixed: the support code calls it once, and a check of an address calls nothing of V8. For any other memory, `GetGuestMemory()` asks V8 where the memory is, each time an import starts (E4.4), also for an import that reads no memory. So a guest that is linked with a maximum memory size equal to the initial one is faster. The env asks V8 with `WasmMemoryObject::IsAtMaximum()`, which a patch adds to V8 (`v8/include/v8-wasm.h`).
- **The end.** The env keeps its handles until it is destroyed (E4.6). On a dead instance nothing uses them: no import of the instance runs any more (E5.2), and the glue calls no raw export function of a dead instance.

## 10. The import binding

### 10.1 How V8 binds an import

V8 has no C++ function type for a Wasm import: an import is a JavaScript function in the import object. The engine layer makes one for each import, from a `v8::FunctionTemplate`, and puts the functions of each `cobalt_` namespace into an object of that name (`AddImports`, chapter 9).

Such a function has two C++ entry points:

| Entry point | Gets | When V8 calls it |
|---|---|---|
| the *fast function*, a `v8::CFunction` | C++ values | when the guest calls the import: straight from the guest's compiled code, with no JavaScript in between |
| the *slow function*, a `v8::FunctionCallback` | JavaScript values | in every other case: when a script calls the function, when the flag `--turbo-fast-api-calls` is off, or when this build of V8 can't pass a type of the signature to C++ directly (the warning below) |

V8 uses the fast function only if the JavaScript function has no `v8::Signature`, accepts any receiver, and has C++ parameter types that match the Wasm type that the module declares, with 64-bit integers declared as `kBigInt`. The engine layer makes the functions so.

**Warning**: **on some builds, an import with an `i64`, an `f32` or an `f64` always uses the slow function.** V8 calls the fast function only if it can pass every value of the import's Wasm type to C++ directly, and that depends on the build:

| Build of V8 | Imports that use the fast function |
|---|---|
| 64-bit (x64, arm64) | every import. Two builds that no device has are exceptions: on macOS for arm64, an import with more than 7 Wasm parameters uses the slow function, and so does an import with an `f32` or an `f64` on a build that runs the compiled code in V8's simulator. |
| 32-bit (arm, x86), such as `android-arm` and `android-x86` | an import whose parameters and result are all `i32`. If one of them is an `i64`, an `f32` or an `f64`, V8 calls the slow function, every time. The slow function converts each value, and an `i64` is a BigInt there, which V8 allocates. |
| without V8's optimizing compiler, as on tvOS | none |

The binding is correct on every build: the two functions of an import do the same (E5.2), and only the cost of a call differs. What that means for an import that the guest calls often on 32-bit devices:

- A parameter or a result of the type `int64_t` or `uint64_t` is an `i64`, a `float` is an `f32`, and a `double` is an `f64`. An import that has one is slow there, as `seek(Handle player, int64_t seek_to_timestamp)` of `player` is.
- A string, an array, a struct, and any parameter with `*` are passed as `i32` values. An import that has only these is fast there.

### 10.2 What the engine generator writes

For each import the engine generator writes two functions, which do the steps of E5.2. Each has the name of the import's raw function, in the namespace `fast` or `slow`. For an import with no result, both return nothing. These are the two of `cobalt_system.set_timer`, the import `set_timer` of `system` (10.1 of the specification). From the namespace `fast` of `cobalt/wasm/gen/v8/v8_import_binding.cc`:

```cpp
// cobalt_system.set_timer: [i32 i32 i32] -> [i32]
uint32_t cobalt_system_set_timer(v8::Local<v8::Object> receiver_,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback) {
  WasmEnv* env_ = WasmEnv::ForImport();
  if (!env_) {
    return 0;
  }
  return raw::cobalt_system_set_timer(*env_, delay_ms, repeat, callback);
}
```

From the namespace `slow` of the same file:

```cpp
// cobalt_system.set_timer: [i32 i32 i32] -> [i32]
void cobalt_system_set_timer(const v8::FunctionCallbackInfo<v8::Value>& info_) {
  v8::Local<v8::Context> context_ = info_.GetIsolate()->GetCurrentContext();
  uint32_t delay_ms;
  uint32_t repeat;
  uint32_t callback;
  if (!ArgFromV8(context_, info_[0], &delay_ms) ||
      !ArgFromV8(context_, info_[1], &repeat) ||
      !ArgFromV8(context_, info_[2], &callback)) {
    return;  // The conversion has thrown.
  }
  // After the conversions: they can run a script, which can shut the
  // instance down.
  WasmEnv* env_ = WasmEnv::ForImport();
  if (!env_) {
    SetResult(info_, uint32_t{0});
    return;
  }
  SetResult(info_,
            raw::cobalt_system_set_timer(*env_, delay_ms, repeat, callback));
}
```

`WasmEnv::ForImport` is in the support code (`wasm_env.h`): the fast function and the slow one both call it. It does steps 1 and 2 of E5.2: it gives the env of the thread whose instance is alive, or null (chapter 9). For a memory that is not fixed, it also asks the engine layer where the memory is now (E4.4).

*The table of the imports* has the two functions of each import, with the fast one declared to V8. The engine layer reads it to make the JavaScript functions of the imports, as the section above describes. `v8_binding_table.h` declares `GetV8Imports()`, and `v8_import_binding.cc` defines it, because the binding functions are there. It is a function, and not a constant: V8 makes a `v8::CFunction` when the program runs (`v8::CFunction::Make` is not `constexpr`). From `cobalt/wasm/gen/v8/v8_import_binding.cc`, with the first two and the last four of its 41 rows:

```cpp
base::span<const V8Import> GetV8Imports() {
  // An i64 is a 64-bit integer in a fast function, and a BigInt in a slow
  // one.
  constexpr auto kBigInt = v8::CFunctionInfo::Int64Representation::kBigInt;
  static const V8Import kImports[] = {
      {"cobalt_runtime", "take", &slow::cobalt_runtime_take,
       v8::CFunction::Make(&fast::cobalt_runtime_take, kBigInt)},
      {"cobalt_drm", "create_system", &slow::cobalt_drm_create_system,
       v8::CFunction::Make(&fast::cobalt_drm_create_system, kBigInt)},
      // ...
      {"cobalt_system", "monotonic_time", &slow::cobalt_system_monotonic_time,
       v8::CFunction::Make(&fast::cobalt_system_monotonic_time, kBigInt)},
      {"cobalt_system", "wall_time", &slow::cobalt_system_wall_time,
       v8::CFunction::Make(&fast::cobalt_system_wall_time, kBigInt)},
      {"cobalt_system", "set_timer", &slow::cobalt_system_set_timer,
       v8::CFunction::Make(&fast::cobalt_system_set_timer, kBigInt)},
      {"cobalt_system", "cancel_timer", &slow::cobalt_system_cancel_timer,
       v8::CFunction::Make(&fast::cobalt_system_cancel_timer, kBigInt)},
  };
  return kImports;
}
```

The generated functions, in detail:

- **The parameters have the names of the raw function's parameters** (R16.28), which the binding description carries. Every name that the binding adds ends in an underscore: `receiver_`, `info_`, `context_`, `env_` (E3.3). No IDL name ends in one, so the two can't clash. The import `get_info(Handle player, Info* info)` of `player` (`cobalt/wasm/idl/player.widl`) has a parameter `info`. Without the underscores it would clash with the `info` of the slow function, and the function would not compile. From the namespace `slow` of `cobalt/wasm/gen/v8/v8_import_binding.cc`:

```cpp
// cobalt_player.get_info: [i32 i32] -> []
void cobalt_player_get_info(const v8::FunctionCallbackInfo<v8::Value>& info_) {
  v8::Local<v8::Context> context_ = info_.GetIsolate()->GetCurrentContext();
  uint32_t player;
  uint32_t info;
  if (!ArgFromV8(context_, info_[0], &player) ||
      !ArgFromV8(context_, info_[1], &info)) {
    return;  // The conversion has thrown.
  }
  // After the conversions: they can run a script, which can shut the
  // instance down.
  WasmEnv* env_ = WasmEnv::ForImport();
  if (!env_) {
    return;
  }
  raw::cobalt_player_get_info(*env_, player, info);
}
```

- **The fast function has no `v8::FastApiCallbackOptions&` parameter.** V8 passes one, with the isolate and the data of the function, to a fast function that declares it as its last parameter. The binding uses neither, and finds the env through the thread (chapter 14), so its fast functions declare none.
- **The slow function finds the env after it has converted the arguments.** A conversion of a value that does not come from Wasm can run a script, which can shut the instance down.
- **A 64-bit integer.** An `i64` is a `uint64_t` in the fast function and a BigInt in the slow one. The import `seek(Handle player, int64_t seek_to_timestamp)` of `player` has one. Its slow function converts the argument with the `ArgFromV8` for a `uint64_t`, which takes a BigInt (chapter 8). Its fast function, from the namespace `fast` of the same file:

```cpp
// cobalt_player.seek: [i32 i64] -> []
void cobalt_player_seek(v8::Local<v8::Object> receiver_,
                        uint32_t player,
                        uint64_t seek_to_timestamp) {
  WasmEnv* env_ = WasmEnv::ForImport();
  if (!env_) {
    return;
  }
  raw::cobalt_player_seek(*env_, player, seek_to_timestamp);
}
```

- **Every Wasm type**, from `zeta`, the interface of the test data (`cobalt/wasm/tools/v8_binding/testdata/matrix_description.json`). Its import `mix_i64` has a parameter of each Wasm type, and its result is an `i64`. Three of its parameters are named after things that the binding uses itself, `info`, `v8` and `receiver`, to show that they do not clash. A parameter named `v8` does not hide the namespace `v8`: C++ looks only for namespaces and types in front of `::`. The test data gives the raw function of `mix_i64` the name `cobalt_zeta_raw_mix_i64`, and the binding functions have that name (E3.2). From the import binding that the engine generator writes for the test data, the function in the namespace `slow`:

```cpp
// cobalt_zeta.mix_i64: [i32 i64 f32 f64] -> [i64]
void cobalt_zeta_raw_mix_i64(const v8::FunctionCallbackInfo<v8::Value>& info_) {
  v8::Local<v8::Context> context_ = info_.GetIsolate()->GetCurrentContext();
  uint32_t info;
  uint64_t v8;
  float options;
  double receiver;
  if (!ArgFromV8(context_, info_[0], &info) ||
      !ArgFromV8(context_, info_[1], &v8) ||
      !ArgFromV8(context_, info_[2], &options) ||
      !ArgFromV8(context_, info_[3], &receiver)) {
    return;  // The conversion has thrown.
  }
  // After the conversions: they can run a script, which can shut the
  // instance down.
  WasmEnv* env_ = WasmEnv::ForImport();
  if (!env_) {
    SetResult(info_, uint64_t{0});
    return;
  }
  SetResult(info_,
            raw::cobalt_zeta_raw_mix_i64(*env_, info, v8, options, receiver));
}
```

## 11. The export binding

### 11.1 How V8 calls an export

For V8 an export is a JavaScript function. The engine layer looks it up by its name when the module is instantiated, and keeps it (chapter 9). C++ calls the function with JavaScript values: an `i32`, an `f32` or an `f64` as a Number, and an `i64` as a BigInt (chapter 8).

`V8WasmEnv::ExportCall`, of the engine layer, makes one call of one export. It does the steps of E6.2:

- It calls the function that was looked up for the export. No script runs during the call, and no pending microtask is let run (E6.3).
- If the instance is dead or gone after the call, it gives the zero value.
- If the call ended with an exception, it reports a fault, and gives the zero value. The exception is a trap of the guest, or an argument that V8 could not convert. If V8 ended the call because it terminates the execution of the thread, as it does for a worker that is terminated while guest code runs, it reports no fault, and gives the zero value.
- It looks at the result before it reads it: an `i32` has to be a 32-bit integer, an `i64` a BigInt, and an `f32` or an `f64` a Number. If it is not, it reports a fault, and gives the zero value. What an export with no result returns is not looked at.

### 11.2 What the engine generator writes

For each export the engine generator defines the raw function (E6.1). The function makes an `ExportCall`, converts each argument to a JavaScript value, and ends with `Run`, for an export with no result, or with `RunI32`, `RunI64`, `RunF32` or `RunF64`, for a result of that Wasm type. The start of the code of `cobalt/wasm/gen/v8/v8_export_binding.cc`, with the first two run functions of `runtime` (4.7 of the specification):

```cpp
namespace cobalt::wasm::raw {

// cobalt_runtime_run_v: [i32] -> []
void cobalt_runtime_run_v(WasmEnv& env, uint32_t id) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_runtime_run_v);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), id),
  };
  call_.Run(args_);
}

// cobalt_runtime_run_vi: [i32 i32] -> []
void cobalt_runtime_run_vi(WasmEnv& env, uint32_t id, uint32_t a0) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_runtime_run_vi);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), id),
      ArgToV8(call_.isolate(), a0),
  };
  call_.Run(args_);
}
```

An export that is not a run function is bound in the same way. An export without a payload has its parameters as Wasm values. An export with a payload has one Wasm parameter, the payload size. The exports of the source tree are run functions with no result, so these are `on_suspend` and `on_deep_link` of `app` (10.2 of the specification), from `v8_export_binding.cc` as it is generated with `app`:

```cpp
// cobalt_app_on_suspend: [i32] -> []
void cobalt_app_on_suspend(WasmEnv& env, uint32_t will_resume) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_app_on_suspend);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), will_resume),
  };
  call_.Run(args_);
}

// cobalt_app_on_deep_link: [i32] -> [i32]
uint32_t cobalt_app_on_deep_link(WasmEnv& env, uint32_t payload_size) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_app_on_deep_link);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), payload_size),
  };
  return call_.RunI32(args_);
}
```

Every Wasm type, and a function with no parameters, from `zeta`, the interface of the test data (chapter 10). The locals of a raw export function are `call_` and `args_`; the parameters of the export of `zeta` are named `call`, `args`, `result` and `v8`. The test data gives that export the Wasm name `zeta_sum_f64`, and its raw function the name `cobalt_zeta_custom_sum`: the enumerator of `V8Export` has the first, and the function has the second (E3.2). From the export binding that the engine generator writes for the test data:

```cpp
// zeta_sum_f64: [i32 i64 f32 f64] -> [f64]
double cobalt_zeta_custom_sum(WasmEnv& env,
                              uint32_t call,
                              uint64_t args,
                              float result,
                              double v8) {
  V8WasmEnv::ExportCall call_(env, V8Export::zeta_sum_f64);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), call),
      ArgToV8(call_.isolate(), args),
      ArgToV8(call_.isolate(), result),
      ArgToV8(call_.isolate(), v8),
  };
  return call_.RunF64(args_);
}

// zeta_ping: [] -> []
void cobalt_zeta_ping(WasmEnv& env) {
  V8WasmEnv::ExportCall call_(env, V8Export::zeta_ping);
  call_.Run({});
}
```

# Part IV. Instantiation in Cobalt

This part describes how a guest module is instantiated in Cobalt, where the engine is V8 inside Blink: the function that a page calls, what that function does, and how long the instance lives. The code is in `third_party/blink/renderer/modules/cobalt/wasm/`: `CobaltWebAssembly`, and `CobaltWasmContext`, which owns the env of a context. Both are hand-written, and are built on `V8WasmEnv` (chapter 9).

## 12. The `CobaltWebAssembly` API

Script instantiates a guest module with `CobaltWebAssembly.instantiate()`. The namespace is in dedicated workers and in windows, in secure contexts. Only a dedicated worker has `instantiate()`, `fault` and `faultMessage` (chapter 14). A window has `abiVersion` alone, so that a page can read the version before it starts a worker:

```webidl
// Instantiates a guest module of the Cobalt Wasm IDL. A guest runs in a
// dedicated worker: a window has the namespace with `abiVersion` only.
[
    Exposed=(Window,DedicatedWorker),
    SecureContext
] namespace CobaltWebAssembly {
    // The version of the Cobalt Wasm ABI: {major, minor}.
    [CallWith=ScriptState] readonly attribute object abiVersion;

    // Resolves with the message of the fault that ended the instance of this
    // thread: what the guest did. It stays pending while there is no fault.
    [Exposed=DedicatedWorker, CallWith=ScriptState]
    readonly attribute Promise<DOMString> fault;

    // The same message, or null while no fault has ended the instance.
    [Exposed=DedicatedWorker, CallWith=ScriptState]
    readonly attribute DOMString? faultMessage;

    // Like WebAssembly.instantiate(source, importObject), with the same
    // results. It also binds every import of a "cobalt_" namespace.
    // `importObject` has the other imports of the module: it must not have a
    // property whose name starts with "cobalt_". A thread has one instance
    // at a time: on a thread that has one, also a dead one, or that is
    // instantiating one, this rejects with an InvalidStateError. After an
    // instantiation that failed, script can call it again.
    [Exposed=DedicatedWorker, CallWith=ScriptState, RaisesException]
    Promise<any> instantiate(any source, optional object importObject);
};
```

| Member | What it is |
|---|---|
| `abiVersion` | an object with the members `major` and `minor`: the ABI version that `runtime` declares (R4.21). A window has it too. How a page uses it is not defined yet (chapter 9 of the specification). |
| `fault` | in a dedicated worker only: a promise that Cobalt resolves with the message of the fault that ended the instance of this thread (R15.1). It is the same promise before and after `instantiate()`. It stays pending while there is no fault, and it is never rejected. Cobalt resolves it in a task after the fault, not inside the call that faulted (E4.5). |
| `faultMessage` | in a dedicated worker only: the same message, from the moment of the fault, or null while no fault has ended the instance. |
| `instantiate(source, importObject)` | instantiates a guest module, in a dedicated worker only. `source` and the result are those of `WebAssembly.instantiate()`: the bytes of a module give an object with `module` and `instance`, and a `WebAssembly.Module` gives the instance. `importObject` has the imports of the module that are not in a `cobalt_` namespace. It must not have a property whose name starts with `cobalt_`. |

Cobalt keeps the rules of this document for the imports of the `cobalt_` namespaces, which it binds. The imports that the page gives with `importObject` are the page's own: Cobalt passes them to V8 as they are, and the page is responsible for what they do.

> [!WARNING]
> A function that the page gives as an import runs in the middle of the guest's code, and that can be inside a call from Cobalt to the guest. It should not call an export of the guest: the guest would be entered again while it runs, which the guest binding does not expect. Cobalt does not prevent it.

## 13. What `instantiate()` does

1. It copies the imports of the page from `importObject` into a new import object. It rejects the promise with a `TypeError` if one of them has a name that starts with `cobalt_`.
2. It creates the env, with `V8WasmEnv::Create` (E4.7, step 1). The `CobaltWasmContext` of the context owns it. If the thread has an env already, also one whose instance is dead or whose instantiation is in progress (chapter 14), `Create` gives none, and it rejects the promise with an `InvalidStateError`, whose message is "A thread has one Cobalt Wasm instance at a time, and this thread has its instance, or is instantiating it." The env that the thread has, and its instance, stay as they are.
3. It adds the import binding to the import object, with `AddImports`: one object for each `cobalt_` namespace, with a function for each row of `GetV8Imports()` (chapter 8).
4. It calls `WebAssembly.instantiate(source, imports)` of V8, which compiles and instantiates the module (E4.7, step 2). A start function runs here. It does not call an import of a `cobalt_` namespace (R14.7, E4.10).
5. When V8 is done, it attaches the instance, with `Attach`: the env takes the memory, and the function of each name of `kV8ExportNames`, from the exports of the instance, keeps the instance alive from then on, and marks it ready (E4.7, steps 3 and 4). If the memory or an export is missing, it rejects the promise with a `WebAssembly.LinkError`.
6. It resolves the promise with what V8 gave. Script gets the instance only now, so script can't call the guest before step 5.

If the instantiation fails, the env is destroyed, and the promise is rejected. Script can then call `instantiate()` again on the same thread.

Cobalt trusts the script of the page, as it trusts the guest. `instantiate()` calls `WebAssembly.instantiate` of the context, and reads the `exports` of the instance, and script can replace both. The host stays safe either way: it checks every address of the guest before it reads or writes there (R12.9), and the kind of every result that it reads (E6.2).

## 14. One instance for each thread

A guest runs in a dedicated worker. A window does not have `CobaltWebAssembly.instantiate()`, for two reasons. Guest code would block the page while it runs. And a context keeps its env until it is destroyed, also when the instance is dead (chapter 15): a window could get a new instance after a fault only with a reload or a navigation.

The thread of a worker ends with the worker. A page that needs a new instance after a fault ends the worker and starts another. After an instantiation that failed, the worker can call `instantiate()` again.

So an import finds its env through the thread: `WasmEnv::ForImport` takes the env of the thread, which a thread-local pointer of the support code names. A function of an import that has outlived its env finds none, and its import does nothing, unless the thread has a later instance (chapter 9).

## 15. How long an instance lives

An instance lives as long as its env. The env keeps the instance alive (chapter 9), and the env belongs to the context: `CobaltWasmContext` owns it. Script does not decide how long the instance lives: it lives on when script has let go of the `instance` object.

The env stops in these cases:

| When | What happens |
|---|---|
| The worker ends: the page ends it or goes away, or the worker closes itself | The context of the worker is destroyed. Script can't run in it any more, so the guest can't either. The env is destroyed at once, and the resources of the instance with it. V8 frees the instance afterwards. |
| The instantiation fails | See chapter 13. |

When the env stops, every `WasmEnvPtr` to it is null, as for a dead instance (R16.6).

Script need not keep `instance` reachable. Cobalt calls the exports and the callbacks of the guest without script, and goes on calling them until the worker ends, or until a fault. To stop a guest, the page ends its worker.

After a fault the instance is dead (chapter 15 of the specification), and its resources are destroyed in a task that follows (R15.7). The page learns of the fault from `CobaltWebAssembly.fault` or `faultMessage` (chapter 12). Its env stays until the worker ends, and keeps the dead instance until then. For a new instance the page starts over, with a new worker.

## 16. An example

The guest runs in a dedicated worker (chapter 14). The script of the worker:

```js
// guest_worker.js
async function startGuest(url) {
  const response = await fetch(url);
  const bytes = await response.arrayBuffer();

  // Cobalt binds the imports of the cobalt_ namespaces. The worker gives the
  // other imports of the module, if it has any. Cobalt keeps the instance
  // alive: the worker need not hold what this gives (chapter 15).
  await CobaltWebAssembly.instantiate(bytes, {
    page: {log_number: (value) => console.log(value)},
  });
}

startGuest('app.wasm').then(
    () => self.postMessage({started: true}),
    (error) => self.postMessage({started: false, reason: String(error)}));
```

The script of the page:

```js
function startGuestWorker() {
  const worker = new Worker('guest_worker.js');
  worker.onmessage = (event) => {
    if (!event.data.started) {
      // The module is not valid, or it does not export what the IDL files
      // declare. This page gives up, and ends the worker. The worker could
      // also call instantiate() again, with another module.
      console.error(event.data.reason);
      worker.terminate();
    }
  };
  return worker;
}

let guestWorker = startGuestWorker();
```

From then on Cobalt calls the exports that the IDL files declare, and the callbacks that the guest passes. How the guest starts to run is not defined yet.

# Appendix A. Example files

## A.1 `binding_description.json`

From `cobalt/wasm/gen/host/binding_description.json`, which the IDL generator writes for the IDL files of `cobalt/wasm/idl/`: the object of `runtime`, which is the first of its six interface objects, and the object of `system`, which is the last. Each function is on one line.

```json
{
  "version": 1,
  "interfaces": [
    {
      "name": "runtime",
      "namespace": "cobalt_runtime",
      "raw_header": "cobalt/wasm/gen/host/runtime_raw.h",
      "imports": [
        {"name": "take", "raw_function": "cobalt_runtime_take", "params": ["i32", "i32", "i32"], "results": ["i32"], "raw_params": ["dst", "size", "capacity"]}
      ],
      "exports": [
        {"name": "cobalt_runtime_run_v", "raw_function": "cobalt_runtime_run_v", "params": ["i32"], "results": [], "raw_params": ["id"]},
        {"name": "cobalt_runtime_run_vi", "raw_function": "cobalt_runtime_run_vi", "params": ["i32", "i32"], "results": [], "raw_params": ["id", "a0"]},
        {"name": "cobalt_runtime_run_vii", "raw_function": "cobalt_runtime_run_vii", "params": ["i32", "i32", "i32"], "results": [], "raw_params": ["id", "a0", "a1"]},
        {"name": "cobalt_runtime_run_viii", "raw_function": "cobalt_runtime_run_viii", "params": ["i32", "i32", "i32", "i32"], "results": [], "raw_params": ["id", "a0", "a1", "a2"]}
      ]
    },
    ...
    {
      "name": "system",
      "namespace": "cobalt_system",
      "raw_header": "cobalt/wasm/gen/host/system_raw.h",
      "imports": [
        {"name": "monotonic_time", "raw_function": "cobalt_system_monotonic_time", "params": ["i32"], "results": [], "raw_params": ["time"]},
        {"name": "wall_time", "raw_function": "cobalt_system_wall_time", "params": ["i32"], "results": [], "raw_params": ["time"]},
        {"name": "set_timer", "raw_function": "cobalt_system_set_timer", "params": ["i32", "i32", "i32"], "results": ["i32"], "raw_params": ["delay_ms", "repeat", "callback"]},
        {"name": "cancel_timer", "raw_function": "cobalt_system_cancel_timer", "params": ["i32"], "results": [], "raw_params": ["timer"]}
      ],
      "exports": []
    }
  ]
}
```

From `binding_description.json` as it is generated with `app` (10.2 of the specification), the object of `app`:

```json
    {
      "name": "app",
      "namespace": "cobalt_app",
      "raw_header": "cobalt/wasm/gen/host/app_raw.h",
      "imports": [
        {"name": "set_tags", "raw_function": "cobalt_app_set_tags", "params": ["i32", "i32"], "results": [], "raw_params": ["tags", "tags_count"]},
        {"name": "when_ready", "raw_function": "cobalt_app_when_ready", "params": ["i32"], "results": [], "raw_params": ["callback"]}
      ],
      "exports": [
        {"name": "cobalt_app_on_suspend", "raw_function": "cobalt_app_on_suspend", "params": ["i32"], "results": [], "raw_params": ["will_resume"]},
        {"name": "cobalt_app_on_deep_link", "raw_function": "cobalt_app_on_deep_link", "params": ["i32"], "results": ["i32"], "raw_params": ["payload_size"]}
      ]
    },
```

In that file, the `exports` of `runtime` start with the run function that the `runtime` of 10.2 of the specification adds:

```json
        {"name": "cobalt_runtime_run_i", "raw_function": "cobalt_runtime_run_i", "params": ["i32"], "results": ["i32"], "raw_params": ["id"]},
```

# Appendix B. Files and folders

The files of the host side, and who writes each. The paths are those of the `#include` lines in this document and in the specification. The generated files are checked in, in the folder `gen/`.

| Path | Content | Written by | Defined in |
|---|---|---|---|
| `cobalt/wasm/host/core/` | the support code of the host binding, for every engine: `WasmEnv`, `WasmEnvPtr`, `WasmResource`, `PayloadWriter`, the checked access to the guest's memory, the `guest::` types of a string and an array, and the raw function of the import `take` | hand | 16.2 of the specification |
| `cobalt/wasm/gen/host/` | the generated host binding: `<interface>_host.h`, `<interface>_raw.h` and `<interface>_glue.cc` of each interface, and `sources.gni`, the list of these files | the IDL generator | 16.1 of the specification |
| `cobalt/wasm/gen/host/binding_description.json` | the binding description | the IDL generator | chapter 3 |
| `cobalt/wasm/v8/` | the engine layer for V8: `v8_wasm_env.h`, `v8_wasm_env.cc` and `v8_wasm_values.h` | hand | chapters 8 to 11 |
| `cobalt/wasm/gen/v8/` | the generated engine binding for V8: `v8_binding_table.h`, `v8_import_binding.cc`, `v8_export_binding.cc`, and `sources.gni`, the list of the three | the engine generator for V8 | chapters 8, 10 and 11 |
| `third_party/blink/renderer/modules/cobalt/wasm/` | the engine layer in Blink: `CobaltWebAssembly` (`cobalt_web_assembly.idl`, `.h`, `.cc`), and the owner of the env of a context (`cobalt_wasm_context.h`, `.cc`) | hand | Part IV |
| `v8/include/v8-wasm.h`, `v8/src/api/api.cc` | a patch for V8: `WasmMemoryObject::IsAtMaximum()` | hand | chapter 9 |

The code depends in one direction: Blink on `cobalt/wasm/v8`, that on `cobalt/wasm/host/core`, and the generated files of `gen/host/` on `cobalt/wasm/host/core`; those of `gen/v8/` on `cobalt/wasm/v8`, on `cobalt/wasm/host/core` and on `gen/host/`. Three hand-written parts each include one generated header: `cobalt/wasm/host/core` includes `runtime_raw.h`, `cobalt/wasm/v8` includes `v8_binding_table.h`, and Blink includes `runtime_host.h` of `gen/host/`, for the version of the ABI (chapter 12). Everything under `cobalt/wasm` is in the namespace `cobalt::wasm`.

What a generator has to know of the paths:

- **The IDL generator** writes the `raw_header` of each interface into the binding description as an `#include` line has it: `cobalt/wasm/gen/host/<interface>_raw.h`.
- **The engine generator for V8** writes these `#include` lines: each `raw_header`, `cobalt/wasm/gen/v8/v8_binding_table.h`, `cobalt/wasm/v8/v8_wasm_env.h`, `cobalt/wasm/v8/v8_wasm_values.h`, and, in `v8_export_binding.cc`, `cobalt/wasm/host/core/wasm_env.h`.
