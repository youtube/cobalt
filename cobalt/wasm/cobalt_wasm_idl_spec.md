# Cobalt Wasm IDL

This document defines the Cobalt Wasm IDL: the language in which the functions and the data types that cross between Cobalt and its app are declared, what crosses between the two at the WebAssembly level, and the C++ and Rust code that is generated from the IDL files. It is for those who write IDL files, and for those who write host code or app code with the generated code. It is the first of three documents that together specify the Cobalt Wasm IDL (1.4).

| Part | Content |
|---|---|
| I. Overview | the goals, the terms, and how host and guest run together |
| II. The IDL | the language: files and interfaces, names, types and declarations |
| III. The wire ABI | what crosses at the WebAssembly level: the layout of the data, imports, exports and callbacks, and faults |
| IV. The C++ host binding | the generated C++ code, and what host code provides |
| V. The Rust guest binding | the generated Rust code, and what app code provides |
| Appendix A | the grammar of the IDL |

# Part I. Overview

## 1. Why an IDL

### 1.1 The problem

Cobalt runs an app that is compiled to WebAssembly. Cobalt is the *host*, written in C++. The app is the *guest*, written in Rust. All that the two share is what WebAssembly gives them: functions whose parameters and results are 32-bit and 64-bit numbers, and the guest's memory, which is a block of bytes.

Everything else has to be built on that. A string, an array or a struct crosses as bytes at an address. Both sides have to agree on the layout of those bytes, on who owns them and for how long, and on the name and the Wasm type of every function. A callback crosses as a number that the guest gives out and the host hands back later.

Written by hand, this is the same work twice for every function, in two languages:

| By hand | With the IDL |
|---|---|
| Each function is written on both sides, and the two have to match byte for byte. | Each function is declared once. Both sides are generated from the declaration. |
| A mismatch is not a compile error. It shows when the program runs, as wrong data or as damaged memory. | The two sides can't differ: they come from the same file. |
| Each author picks a layout and rules of ownership for their own functions. | One layout and one set of rules, written down in Part III. |
| The host has to check every address that the guest passes. One check that is forgotten lets a guest bug damage the host. | The generated code makes every check, for every function. |
| Host code and app code are full of addresses, sizes and Wasm values. | Host code and app code use ordinary C++ and Rust types. |
| Host code calls the WebAssembly engine directly, and has to change with it. | Only the engine binding knows the engine. |

So the Cobalt Wasm IDL is a language in which the functions and the data types that cross are declared, and this document is the contract that the generated code of both sides keeps. Section 1.2 states its goals.

### 1.2 Goals
- **One declaration.** Every function and type that crosses between host and guest is declared once, in an IDL file. Both sides are generated from it.
- **Plain code on both sides.** Host code and app code use ordinary C++ and Rust types. They do not deal with Wasm values, addresses or layouts: the bindings do (Parts IV and V).
- **A wire ABI that is written down.** Part III defines every Wasm value and every byte that crosses, so each binding can be written, checked and tested against it without the other.
- **A low cost for each call.** Arguments are borrowed. The host uses the guest's data where it is (R12.5), and data for the guest is copied once, into memory that the guest chooses (13.4).
- **A guest bug does not damage the host.** The host checks every address of the guest before it reads or writes there (R12.9). A bug that the host detects is a fault: it ends the instance, and nothing else (chapter 15).
- **Host code does not depend on the engine.** Only the engine binding knows the WebAssembly engine.

### 1.3 Non-goals
- **Other languages.** The IDL and the wire ABI do not depend on C++ or Rust, but only these two bindings are specified.
- **Defence against a hostile guest.** The guest is an app that is built with the generated guest binding. The host's checks keep a guest bug from making the host read or write outside the guest's memory (R12.9), and end the instance when they find one (chapter 15). They do not cover every value: an enum value from the guest is checked only in builds with `DCHECK`s on (R12.10), and R12.11 and 15.3 list what the host does not check.
- **Calls that nest, and threads.** An instance runs on one thread (R7.14), and the host never calls the guest while an import is running (R7.15). A function gives its result when it returns: what arrives later is delivered through a callback.

### 1.4 The documents

Three documents together specify the Cobalt Wasm IDL. This one is the specification. The other two build on it: they use its terms and cite its rules.

| Document | File | What it defines | Its rules |
|---|---|---|---|
| the specification, which is this document | `cobalt_wasm_idl_spec.md` | the IDL, the wire ABI, the C++ host binding and the Rust guest binding | `R`, such as R13.9 |
| the engine binding document | `cobalt_wasm_idl_engine_binding.md` | how the host binding is connected to a WebAssembly engine, the binding for V8, and how a guest module is instantiated in Cobalt | `E`, such as E5.2 |
| the generators document | `cobalt_wasm_idl_generators.md` | the two tools that write the generated code: the IDL generator and the engine generator for V8 | `G`, such as G6.1 |

The letter of a rule says which document has it. Those who write IDL files, host code or app code need this document only. The engine binding document is for those who bring the binding to an engine, and the generators document is for those who build Cobalt and its guest or change the tools.

### 1.5 The layers

A call between guest and host passes through these layers. An import goes from left to right, from app code to host code. An export or a callback goes from right to left.

```mermaid
flowchart LR
    subgraph guest["Guest module (Rust)"]
        app["app code"]
        guest_glue["guest glue"]
        guest_raw["guest raw"]
        app <--> guest_glue <--> guest_raw
    end
    engine["WebAssembly engine, such as V8"]
    subgraph host["Host: Cobalt (C++)"]
        engine_binding["engine binding"]
        host_raw["host raw"]
        host_glue["host glue"]
        host_code["host code"]
        engine_binding <--> host_raw <--> host_glue <--> host_code
    end
    guest_raw <--> engine <--> engine_binding
```

| Layer | What it is | Written by | Defined in |
|---|---|---|---|
| app code | the app: it calls the imports, and implements the exports and the callbacks | hand | |
| guest glue | `<interface>.rs` and `<interface>_glue.rs`: turns Rust types into Wasm values and bytes, and back | the IDL generator | 17.3 to 17.6, 17.8 |
| guest raw | `<interface>_raw.rs`: the Wasm imports and exports of the guest module | the IDL generator | 17.7 |
| engine | runs the guest module, and passes Wasm values between the two sides | | |
| engine binding | connects the engine to the raw functions of the host | the engine generator | the engine binding document |
| host raw | `<interface>_raw.h`: one raw function for each import and export, with Wasm values as parameters | the IDL generator | 16.8 |
| host glue | `<interface>_glue.cc`: checks addresses, and turns Wasm values and bytes into C++ types, and back | the IDL generator | 16.9 |
| host code | implements the imports, and calls the exports and the callbacks | hand | 16.4 to 16.7 |

Only the first and the last layer are written by hand for an interface. Only the engine binding knows the engine.

## 2. Terms and conventions

### 2.1 Conventions
- **MUST**, **MUST NOT**, **SHOULD** and **MAY** mark normative rules. Each rule has a number, such as R4.1, which the IDL generator's error messages cite.
- A section is cited by its number, such as 13.4, and a rule as R13.9.

### 2.2 Terms

| Term | Meaning |
|---|---|
| host | Cobalt, which implements imports in C++ |
| guest, guest module | the *guest* is the app that Cobalt runs. It is written in Rust and compiled to one WebAssembly module, the *guest module*. |
| instance | one instantiated guest module; it runs on one thread |
| interface | a named group of declarations, written as an `interface` block (4.3) |
| import | a function the host implements and the guest calls |
| export | a function the guest implements and the host calls by name |
| callback | a guest closure that the guest passes to an import and the host calls later |
| IDL generator | the tool that reads IDL files and writes the host binding, the guest binding and the binding description (R16.2) |
| engine generator | a tool that reads the binding description and writes the code that connects the host binding to one engine. It reads no IDL file. The engine binding document defines what it writes, and the generators document describes the one for V8. |
| binding | the generated code of one side, with its support code: the *host binding* (Part IV) and the *guest binding* (Part V) |
| host code | the hand-written C++ code of Cobalt that implements imports, and calls exports and callbacks |
| app code | the hand-written Rust code of the guest |
| support code | hand-written code that a binding is built on, the same for every interface (16.2, 17.2) |
| glue | the generated code between the functions that host code or app code sees and the raw functions (16.9, 17.8) |
| raw function | a function whose parameters and result are the Wasm values of Part III (16.8). The Rust binding has raw items in the same role (17.7). |
| payload | the block of bytes that carries the arguments of an export or a callback (R13.9) |
| callback id | the number by which the guest passes a callback (R13.2) |
| signature | the letters that name the Wasm type of a callback type (R13.5) |
| fault | a guest bug that the host detects (15.1) |
| dead | what an instance is once the host has shut it down (15.2) |
| engine | the software that runs a guest module, such as V8. The engine binding document defines the *engine layer* and the *engine binding*, which connect the host binding to it. |

## 3. Threads, calls and lifetimes

### 3.1 Instances and threads
- An *instance* is one guest module that the host has instantiated (chapter 14). It has one memory (R14.1).
- An instance runs on one thread, the *instance's thread*: imports, exports and callbacks all run on it (R7.14). Host code on another thread posts a task to the instance's thread (R16.7, R16.23).
- *Informative.* In Cobalt, script in a dedicated worker asks for an instance, with `CobaltWebAssembly.instantiate()`, and a thread has one instance at a time. Cobalt keeps the instance alive, whether or not script holds it: the instance is gone when the worker ends. Part IV of the engine binding document describes this.

### 3.2 When each function may be called

| Function | Called by | When | Rules |
|---|---|---|---|
| an import | the guest | whenever guest code runs, but not while the guest module is instantiated. On a dead instance it does nothing. | R14.7, R15.5 |
| an export | host code | on the instance's thread, once the guest module is instantiated in full (E4.7 of the engine binding document), while no import of the instance is running and no other call from host to guest is in progress. On a dead instance the call does nothing. | R7.15, R15.6, R16.25, R16.26 |
| a callback | host code | as an export. The guest passes a callback to an import, and the host can run it only after that import has returned. Host code keeps it for as long as it wants; running a callback that the guest has dropped does nothing. | R7.15, R13.4, R13.8, R16.21 to R16.23 |

### 3.3 No re-entry
While an import is running, the host calls no export and runs no callback. It does so later, from a task on the instance's thread (R7.15). Three things follow:
- At most one call from host to guest is in progress, so the host has one payload to write, and the guest needs one buffer for it (R13.15).
- The guest's memory does not change while an import runs, so host code can use the guest's data in place for the whole call (R16.16, R16.17).
- In a build that has DCHECKs enabled, a function of host code that breaks the rule is a fatal error of the host (R16.23, R16.25). Another build does not check it.

### 3.4 Argument lifetimes
Arguments are borrowed. The receiver of a string, an array or a struct uses it until the call returns, and copies what it needs to keep (R7.13).

| Call | Who keeps the data, and how long |
|---|---|
| an import | The guest leaves its data in place and unchanged until the import returns (R12.5). Host code sees it there. |
| an export or a callback | Host code keeps its arguments valid and unchanged until the call returns (R16.25). The guest gets one copy, which the host writes into the guest's memory (13.4), and which lives until the export or callback returns (R17.32). |

A callback itself is not an argument of this kind: host code keeps it after the import has returned (R16.22), and the guest decides how long its id stays in use (R13.4).

### 3.5 Faults and dead instances
A guest bug that the host detects is a fault (15.1). A fault is unrecoverable: the host shuts the instance down, and the instance is dead from then on (R15.1). On a dead instance every import does nothing (R15.5), the host does not call the guest (R15.6), and a call from host to guest that was in progress returns the zero value (R15.3). In the host binding, the weak pointer by which host code names an instance is null once the instance is dead (R16.6).

---

# Part II. The IDL

The IDL describes the functions and data types that cross between host and guest. Its syntax is based on C declarations, but an IDL file is not C source: only the IDL generator reads it.

## 4. Files and interfaces

### 4.1 IDL files
- **R4.1** An IDL file MUST have the extension `.widl`. It MUST be UTF-8 text, and outside comments it MUST contain only ASCII characters. It MUST NOT contain a control character (U+0000 to U+001F, and U+007F), in a comment or outside, other than a tab and the end of a line: a line feed, or a carriage return and a line feed.
- **R4.2** IDL files are input to the IDL generator only. They MUST NOT be included in, or compiled as, C or C++ source.

### 4.2 What a file contains
- **R4.3** A file consists of includes (4.4), followed by one or more interface blocks (4.3).
- **R4.4** An interface contains declarations of these kinds:

| Declaration | Section |
|---|---|
| constant | 6.5 |
| enum | 6.4 |
| struct | 6.8 |
| typedef | 6.10 |
| callback type | 6.11 |
| import | 7.1 |
| export | 7.2 |

- **R4.5** Outside an interface block, a file MUST contain only includes and comments. Every declaration is inside an interface block.
- **R4.6** Every include MUST come before the first interface block.
- **R4.7** The only preprocessor line is `#include` (4.4). A file MUST NOT contain `#define`, `#if`, `#ifdef`, `#ifndef`, `#pragma`, include guards or `extern "C"`.

### 4.3 Interfaces
An *interface* is a named group of declarations. Its functions and types belong together, as the clocks and the timers of `system` do. From `cobalt/wasm/idl/system.widl` (10.1):
```c
interface system {

// A point in time, in microseconds.
typedef int64_t Timestamp;

// ...

// Cancels a timer: its callback will not run again. The callback of a timer
// can cancel that timer. It does nothing if the timer has run, for a timer
// that runs once, or is cancelled already.
MODULE_IMPORT void cancel_timer(Handle timer);

}
```
- **R4.8** An interface block consists of `interface`, the interface's name, and its declarations in braces. There is no `;` after the closing brace.
- **R4.9** An interface MAY have no declarations. The IDL generator then generates nothing for it.
- **R4.10** The interface name MUST be a lower-case name (R5.1).
- **R4.11** An interface has exactly one block. Two interface blocks MUST NOT have the same name, whether they are in one file or in different files given to the IDL generator.
- **R4.12** A file MAY contain more than one interface. A file SHOULD contain one interface and have that interface's name as its base name: `system.widl` holds `interface system`. For a file that does not, the IDL generator gives a warning (G5.5 of the generators document). The generated files are named after the interface, not after the IDL file (the generators document).
- **R4.13** A name MUST be declared before it is used: earlier in the same interface, in an earlier interface of the same file, or in an included file.
- **R4.14** Each declaration belongs to the interface whose block contains it. Including a file does not move its declarations into another interface.

**What an interface becomes** *(informative)*

| In | An interface becomes | Example |
|---|---|---|
| the guest module | an import namespace, `cobalt_<interface>`, and the start of every export name | the imports of `system` are in the namespace `cobalt_system`; the exports of `runtime` are named `cobalt_runtime_…` |
| the generated C++ and Rust code | the start of every generated name | `cobalt_system_set_timer`, `CobaltSystemTimerCallback`, `COBALT_DRM_KEY_ID_MAX_SIZE` |
| the IDL generator's output | a set of generated files, named after the interface | for `system`, files named `system…`, such as `system_host.h` and `system.rs` |

Chapter 5 defines how a name of one interface is used in another, and how the generated names are built.

### 4.4 Includes
```c
#include "cobalt/wasm/idl/runtime.widl"
```
- **R4.15** An include MUST name an IDL file, in double quotes, with the `.widl` extension. The angle-bracket form MUST NOT be used. C and C++ headers can't be included.
- **R4.16** A file MAY use the types, callback types, constants and enumerators declared in the files it includes, directly or indirectly.
- **R4.17** A file MUST NOT include itself, directly or indirectly.
- **R4.18** A file reached through more than one include is read once.

How the IDL generator resolves the path is defined in the generators document.

### 4.5 Comments
- **R4.19** A comment starts with `//` and runs to the end of the line. Block comments (`/* */`) MUST NOT be used.

### 4.6 Built-in names
These names are part of the language. A file uses them without including anything, and nothing else can be given one of them (R5.20).

| Kind | Names |
|---|---|
| integer types | `int32_t`, `uint32_t`, `int64_t`, `uint64_t` |
| byte element type | `uint8_t` (array elements only, 6.2) |
| float types | `float`, `double` |
| boolean type | `bool` |
| text type | `string` |
| array types | `ARRAY` |
| optional types | `OPTIONAL` |
| no value | `void` |
| function markers | `MODULE_IMPORT`, `MODULE_EXPORT` |
| declaration words | `interface`, `typedef`, `struct`, `enum`, `const`, `#include` |

### 4.7 The `runtime` interface
`runtime` holds what every interface shares, and the functions that carry callback arguments between host and guest. The `runtime` of the source tree is `cobalt/wasm/idl/runtime.widl`. This is the whole file, without its licence header:
```c
// What every interface shares, and the functions that carry callback
// arguments between host and guest.
interface runtime {

const uint32_t ABI_VERSION_MAJOR = 0;
const uint32_t ABI_VERSION_MINOR = 1;

// The most parameters that a callback passes as Wasm values.
const uint32_t MAX_CALLBACK_PARAMS = 5;

// Names something that the host keeps for the instance, such as a timer. The
// host gives a handle, and the guest passes it back. It is never 0.
typedef uint32_t Handle;

// Not the handle of anything.
const Handle INVALID_HANDLE = 0;

// Size in bytes of an ErrorMessage, including its terminating 0 byte.
const uint32_t ERROR_MESSAGE_SIZE = 256;

// Why an import failed, as the host writes it: UTF-8 text that ends with a 0
// byte, cut to fit. The host writes it only when the import fails and it has a
// reason: otherwise the array stays as the guest passed it. For investigation
// and logs only: the text is not stable.
typedef ARRAY(uint8_t, ERROR_MESSAGE_SIZE) ErrorMessage;

// Writes the payload of the call in progress into the guest's memory.
// `capacity` is the size of the buffer at `dst`, if the host may write later
// payloads there, and 0 if the buffer is for this payload only.
MODULE_IMPORT bool take(uint32_t dst, uint32_t size, uint32_t capacity);

// One run function for each callback signature in use.
MODULE_EXPORT void run_v(uint32_t id);
MODULE_EXPORT void run_vi(uint32_t id, uint32_t a0);
MODULE_EXPORT void run_vii(uint32_t id, uint32_t a0, uint32_t a1);
MODULE_EXPORT void run_viii(uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2);

}
```
- **R4.20** The IDL files given to the IDL generator MUST declare an interface named `runtime`.
- **R4.21** `runtime` MUST declare the `uint32_t` constants `ABI_VERSION_MAJOR` and `ABI_VERSION_MINOR`. Together they are the version of the ABI that the IDL files describe. Chapter 9 will define how the version is used.
- **R4.22** `runtime` MUST declare the `uint32_t` constant `MAX_CALLBACK_PARAMS`, with a value of at least 1. It is the largest number of parameters that a callback type passes as Wasm values: a callback type with more parameters passes them in the payload (R13.9). A run function MUST NOT have more than that many parameters after `id`.
- **R4.23** A name declared in `runtime` can be used in every interface without a qualifier (chapter 5). The names are not built in: a file that uses one MUST include the file that declares `runtime`, directly or through another include (4.4).
- **R4.24** `runtime` MUST declare the import `take`, exactly as shown above. Section 13.4 defines what it does.
- **R4.25** For each callback signature in use (R13.5), `runtime` MUST declare a *run function*, named `run_<signature>`. It is an export. Its first parameter is `uint32_t id`, followed by one parameter for each letter of the signature after the first. Its result is given by the first letter.

| Letter | Type |
|---|---|
| `v` | `void` (result only) |
| `i` | `uint32_t` |
| `j` | `uint64_t` |
| `f` | `float` |
| `d` | `double` |

  The names of the parameters after `id` are free. A callback type whose signature has no run function is an error. A run function that no callback type uses is allowed.
- **R4.26** `runtime` MUST NOT declare any other import or export. It MAY declare constants, enums, structs, typedefs and callback types, as any interface does.

*Informative.* The file above declares the ABI version 0.1. Besides what the rules of this section ask for, it declares the typedef `Handle`, a `uint32_t` that names something that the host keeps for the instance: the handle of a resource (16.10). Its constant `INVALID_HANDLE`, which is 0, is the handle of nothing. It also declares the typedef `ErrorMessage`, an array of `ERROR_MESSAGE_SIZE` bytes in which an import writes why it failed, as text that ends with a 0 byte: `create` of `player` takes one, with `*` (6.9). The file declares the run functions that the callback types of the source tree use, and no others: `run_v` for a callback type with no parameters, such as `TimerCallback` of `system` (10.1); `run_vi` for a callback type whose arguments are in the payload (R13.9), such as `ErrorCallback` of `player`; and `run_vii` and `run_viii` for `StatusCallback` and `DecoderStatusCallback` of `player`, which pass two and three numbers. The example interface `app` has a callback type with a result, which needs one more run function, `run_i`: 10.2 says how its examples are made.

*Informative.* App code never calls `take` and never implements a run function. The generated guest binding does both, and the generated host code calls the run functions. Section 13.2 defines how a callback is run.

### 4.8 How names appear in the guest module (informative)
A guest is one WebAssembly module, built against all the IDL files. In that module:
- **An import has a two-part name.** WebAssembly requires this of every import: a first name, which its specification calls the "module name", and a second name within it. The first name is only a label. It does not refer to another Wasm module, and the IDL needs it for nothing else. This specification calls it the *import namespace*, and uses it to group the imports of one interface: the namespace is `cobalt_<interface>`, and the second name is the function's name. So `set_timer` in the interface `system` is the import `set_timer` in the namespace `cobalt_system`.
- **An export has a single name,** made of the same two parts: `cobalt_<interface>_<name>`. So `run_v` in the interface `runtime` is the export `cobalt_runtime_run_v`, and `on_suspend` in the example interface `app` (10.2) is the export `cobalt_app_on_suspend`.

Part III defines this.

## 5. Names

### 5.1 Name forms
- **R5.1** A *lower-case name* is one or more words joined by single underscores. Each word consists of lower-case ASCII letters and digits, and the first word starts with a letter. So a name never starts or ends with an underscore, and never has two in a row. Examples: `message`, `key_id`, `h264_4k`.
- **R5.2** An *upper-case name* follows the same rule with upper-case letters. Example: `KEY_ID_MAX_SIZE`. A *CamelCase name* is one or more words with nothing between them. Each word is one upper-case ASCII letter followed by one or more lower-case letters and digits. Examples: `Info`, `VideoCodec`, `H264Config`. So a CamelCase name has no underscore and no two upper-case letters in a row, and an abbreviation is written as a word: `HttpServer`, not `HTTPServer`, and `Size2d`, not `Size2D`.

### 5.2 Required forms
- **R5.3** Each name MUST have the form below. A name needs no prefix or suffix, and does not repeat the name of its interface. So a type never has the form of an interface, a function, a field or a parameter. A name of upper-case letters and digits, such as `H264`, is both a CamelCase name and an upper-case name: it has the form, and the words, of the thing that it is declared as.

| Declared thing | Form | Example, from `player.widl` |
|---|---|---|
| interface | lower-case name | `player` |
| struct, enum, typedef, callback type | CamelCase name | `Info`, `State`, `ErrorCallback` |
| import, export | lower-case name | `create` |
| field, parameter | lower-case name | `volume` |
| constant, enumerator | upper-case name | `NO_DURATION`, `PRESENTING` |

### 5.3 Uniqueness
- **R5.4** The names declared in one interface (structs, enums, typedefs, callback types, constants, imports and exports) MUST all be different.
- **R5.5** An interface other than `runtime` MUST NOT declare a name that `runtime` declares.
- **R5.6** A name declared in an interface MUST NOT be the name of an interface. Only an import or an export can have such a name: every other declared name has another form than the name of an interface (R5.3).
- **R5.7** Enumerator names MUST be unique within their enum. Two enums MAY have enumerators with the same name.
- **R5.8** Field names MUST be unique within their struct, and parameter names within their function or callback type. A field or a parameter can have the words of a type's name as its own name, since the two have different forms: `Info* info`.

### 5.4 Using a name
- **R5.9** A name written on its own refers to a declaration of the current interface. If the current interface has none, it refers to a declaration of `runtime`.
- **R5.10** A name of any other interface is written with that interface's name and `::`, as in `media::AudioStreamInfo` and `drm::KEY_ID_MAX_SIZE`. The interface MUST be declared earlier in the same file or in an included file (R4.13).
- **R5.11** The qualified form MUST NOT be used for a name of the current interface or of `runtime`. Each name has one way to be written.
- **R5.12** An enumerator is written with its enum's name and `::`, as in `State::PRESENTING`, or `player::State::PRESENTING` from another interface. Inside its own enum, an earlier enumerator is written on its own.

| Written in the interface `player` | Refers to |
|---|---|
| `Info` | `Info`, declared in `player` |
| `Handle` | `Handle`, declared in `runtime` |
| `media::AudioStreamInfo` | `AudioStreamInfo`, declared in `media` |
| `State::PRESENTING` | the enumerator `PRESENTING` of the enum `State` in `player` |
| `media::VideoCodec::H264` | the enumerator `H264` of the enum `VideoCodec` in `media` |

### 5.5 Generated names
- **R5.13** In the generated C++ and Rust code, the name of a declaration is built from the name of its interface and its declared name, as this table says. The names of `runtime` are built in the same way.

| Declared thing | Generated name | Example, in the interface `player` |
|---|---|---|
| struct, enum, typedef, callback type | `Cobalt<Interface><Name>` | `Info` becomes `CobaltPlayerInfo`; `ErrorCallback` becomes `CobaltPlayerErrorCallback` |
| import, export | `cobalt_<interface>_<name>` | `create` becomes `cobalt_player_create` |
| constant | `COBALT_<INTERFACE>_<NAME>` | `NO_DURATION` becomes `COBALT_PLAYER_NO_DURATION` |
| enumerator, in C++ | `COBALT_<INTERFACE>_<ENUM>_<NAME>` | `PRESENTING` of the enum `State` becomes `COBALT_PLAYER_STATE_PRESENTING`; `NEEDS_DATA` of the enum `DecoderState` becomes `COBALT_PLAYER_DECODER_STATE_NEEDS_DATA` |
| enumerator, in Rust | `<NAME>`, an associated constant of the enum's type | `PRESENTING` of the enum `State` becomes `CobaltPlayerState::PRESENTING` |
| field, parameter | the name as written | `volume` |

  A generated name is built from the words of the names (R5.1, R5.2). The way a name is written in a pattern shows the form in which its words are written: `<interface>` in lower case, joined by underscores; `<INTERFACE>` in upper case, joined by underscores; and `<Interface>` in CamelCase, each word with a capital first letter and its other letters in lower case, with nothing between the words. So `key_id`, `KEY_ID` and `KeyId` have the same two words, and the enum `DecoderState` is `DECODER_STATE` in the name of a C++ enumerator. The `<Name>` of a type is its name as it is written. The generated name of an export is also its Wasm export name (R13.1).
- **R5.14** Two declarations MUST NOT have the same generated name. For example:
  - `x` in the interface `a_b` and `b_x` in the interface `a` would both be `cobalt_a_b_x`;
  - the enumerator `PRESENTING` of the enum `State` in `player` and a constant `STATE_PRESENTING` in the same interface would both be `COBALT_PLAYER_STATE_PRESENTING`;
  - the type `Info` in an interface `tv_guide` and the type `GuideInfo` in an interface `tv` would both be `CobaltTvGuideInfo`.

  A struct, enum, typedef or callback type MUST NOT be named `Exports`: its generated name would be that of the Rust trait for the exports of its interface (R17.21).

### 5.6 Names that can't be used
- **R5.15** A field or parameter name MUST NOT be a built-in name (4.6), such as `string`, a C++20 keyword or alternative token (such as `class`, `new`, `this`, `and`), or a Rust keyword, strict or reserved (such as `type`, `match`, `self`, `abstract`). It MUST NOT be `size_t`, `errno`, `stdin`, `stdout`, `stderr`, `linux` or `unix` either. These are no keywords, but a field or a parameter keeps its name in the generated C++ (R5.13): `size_t` is a type that the glue uses, `errno` and the three streams are macros of the C library, and `linux` and `unix` are macros that some compilers define.
- **R5.16** A parameter name MUST NOT be `env`, `base`, `std`, `host`, `raw` or `cobalt`. The generated C++ uses these names. A parameter of an export MUST NOT be named `payload_size` either: the raw function of an export uses that name for the payload size (R16.28).
- **R5.17** If an import has a `string` parameter named `p`, it MUST NOT have a parameter named `p_len`. If it has a variable-length array parameter named `p`, it MUST NOT have one named `p_count`. The raw function of the import uses those names (R16.28). An export or a callback type passes such a parameter in its payload (R13.9), so its raw function has no such names, and the rule does not apply to it.
- **R5.18** The C++ glue builds the names of its local variables from the names of parameters and fields (R16.33 to R16.41). Two local variables of one generated function MUST NOT have the same name. These are the variables of each function:

  | Generated function | Variables that it always has | Variables for a parameter or a field `p` |
  |---|---|---|
  | the raw function of an import | `result_`, if the import has a result | `p_`, unless `p` is a callback or a scalar without `*` other than an enum (R16.34) |
  | `WriteParams` for the parameters of an export or of a callback type (R16.37) | `header_`, `header_address_` | for an array whose elements are not plain: `p_`, and at depth *n* `p<n>_` (R16.38) |
  | `WriteStruct` of an indirect struct (R16.41) | `guest_` | for a field that is such an array: the same |

  A `WriteParams` or a `WriteStruct` that has an array whose elements are not plain also has the loop indexes `i0_`, `i1_` and so on, one for each depth. The raw function of an import has no such loop: it gives an array to host code as it is in memory (R16.35). It has the loop variables `e0_`, `e1_` and so on, one for each depth of arrays, if it `DCHECK`s an argument that is an array holding an enum (R16.43): a fixed-size array, an array of plain elements, or a fixed-size array that an `OPTIONAL` names (6.13). They count as loop indexes. An optional value has `p_` in the raw function of an import, as a struct has, and no variable in a `WriteParams` or a `WriteStruct` (R16.38). The other generated functions have no variable that is named after a parameter or a field, so the rule says nothing about them: the function of an export, the function that a callback runs, `PayloadSize` and `DataSize` (R16.37, R16.41).

  *Examples of what this forbids.* `MODULE_IMPORT bool f(string result);` has two variables `result_`, and so has `MODULE_IMPORT bool f(Mode result);`, where `Mode` is an enum. `MODULE_EXPORT void g(ARRAY(string) header);` has two variables `header_`, and `MODULE_EXPORT void g(ARRAY(string) header_address);` has two variables `header_address_`. `MODULE_EXPORT void g(ARRAY(string) i0);` has a variable and a loop index `i0_`. `MODULE_IMPORT void f(ARRAY(Box) boxes, string e0);`, where `Box` is a plain struct that holds an enum, has a variable and a loop variable `e0_`. `struct S { ARRAY(string) guest; };` has two variables `guest_` in its `WriteStruct`. An export `g(string header, ARRAY(string) instance, ARRAY(string) result)` is allowed: `header` gets no variable, and `instance_` and `result_` are variables of the function of the export, not of its `WriteParams`. An import `f(ARRAY(string) tags, ARRAY(uint8_t) tags_wire, string i0)` is allowed too: each parameter has one variable, and the function has no loop.
- **R5.19** An interface `x` has the Rust modules `x`, `x_raw` and `x_glue` in the binding crate (R17.2). The name of an interface MUST NOT be a Rust keyword. Each of its three modules MUST NOT have the name `lib`, `alloc`, `core` or `std`, or the name of a module of the support code (17.2). Two interfaces MUST NOT have a module of the same name: `foo` and `foo_raw` can't both be interfaces.
- **R5.20** A declared name MUST NOT be a built-in name (4.6). This holds for the name of an interface, a constant, an enum, an enumerator, a struct, a typedef, a callback type, an import and an export; R5.15 says it for fields and parameters.

## 6. Types

### 6.1 Kinds of type
| Term | Types |
|---|---|
| **scalar type** | an integer type, a float type, `bool` or an enum |
| **plain type** | a scalar type, a fixed-size array or a plain struct |
| **indirect type** | `string`, a variable-length array, an optional type (6.13) or an indirect struct |

- A plain value is self-contained: it has a fixed size and refers to no other memory.
- An indirect value refers to data stored outside itself.
- A struct is *plain* if every field has a plain type, and *indirect* otherwise.
- A typedef (6.10) has the kind of the type it names.
- A callback type (6.11) is neither plain nor indirect.

### 6.2 Integer and float types
| Type | Meaning |
|---|---|
| `int32_t`, `uint32_t` | 32-bit signed and unsigned integers |
| `int64_t`, `uint64_t` | 64-bit signed and unsigned integers |
| `float`, `double` | 32-bit and 64-bit IEEE 754 numbers |
| `uint8_t` | one byte |

- **R6.1** `uint8_t` MUST be used only as the element type of an array (6.6). It isn't a scalar type: it can't be a parameter, a result or a field.
- **R6.2** The language has no other number types. In particular `char`, `short`, `int`, `long`, `unsigned`, `size_t`, `int8_t`, `int16_t` and `uint16_t` MUST NOT be used.

### 6.3 `bool`
`bool` is false or true. It has two forms:

| Where | Form |
|---|---|
| in memory: a struct field, an array element, or the value of a `bool*` parameter | one byte: 0 for false, 1 for true |
| a parameter or a result | a 32-bit value: 0 for false, 1 for true (Part III) |

- **R6.3** A sender MUST send 0 for false and 1 for true, in both forms.
- **R6.4** What a receiver does depends on the form:
  - For a parameter or a result, it MUST treat 0 as false and any other value as true.
  - In memory, the byte MUST be 0 or 1. Neither side checks it. If it is anything else, the receiver's behaviour is undefined.

*Informative.* This is how C++ and Rust themselves store and pass a `bool`, so a generated struct uses the language's own `bool` type. Both languages only ever write 0 or 1 into a `bool`, so another value can come only from a bug in unsafe code.

### 6.4 Enums
From `cobalt/wasm/idl/player.widl`:
```c
// The state of the playback.
enum State {
  // The player has just been made. It expects a call of seek(), to start
  // prerolling.
  INITIALIZED = 0,
  // ...
  PREROLLING = 1,
  // ...
  PRESENTING = 2,
  // ...
  END_OF_STREAM = 3,
  // The player is destroyed, and no more callbacks follow.
  DESTROYED = 4,
};
```
- **R6.5** An enum declaration consists of `enum`, the enum's name, its enumerators in braces, and `;`. The name is written once. It is then used as a type on its own: the IDL does not write `enum` before it.
- **R6.6** An enum MUST have at least one enumerator. A comma after the last enumerator is allowed.
- **R6.7** Every enumerator MUST have an explicit value: an integer constant expression (6.5) whose value is from 0 to 2³² − 1. Enums have no negative values.
- **R6.8** Two enumerators of one enum MUST NOT have the same value: a value has one name.
- **R6.9** An enum value is a 32-bit unsigned value. Both sides use the declared values as written.
- **R6.10** On the wire, an enum value is a `uint32_t`. The enum names the values that the interface declares.
  - The guest MUST send only declared values. The host binding checks this only with a `DCHECK` (R12.10).
  - The host MUST send only declared values. The guest binding does not check what it receives: in the guest, any 32-bit value is a value of the enum's type (R17.8), and app code decides what a value that it does not know means.

**Flags.** A value of an enum type is always exactly one of the enum's enumerators. Enum values have no `|` operator: combining two enumerators gives a number that isn't an enumerator, so the result can't be a value of the enum type. An enum can still name the bits of a set of flags, with one enumerator per bit. The combined value is then passed as a `uint32_t`. No interface of the source tree has such an enum. With names that no interface has, it looks like this:
```c
enum TrackFlag {
  ENABLED = 1 << 0,
  SELECTED = 1 << 1,
};

uint32_t track_flags;   // TrackFlag bits: ENABLED and SELECTED together are 3
```
- **R6.11** A value that holds a combination of enumerators MUST be declared `uint32_t`, not with the enum type. Its comment SHOULD name the enum whose bits it holds.

### 6.5 Constants
From `drm.widl`, `runtime.widl` and `player.widl`, in `cobalt/wasm/idl/`:
```c
const int32_t TICKET_INVALID = -2147483648;
const uint32_t KEY_ID_MAX_SIZE = 16;
const Handle INVALID_HANDLE = 0;
const int64_t NO_DURATION = -1;
```
No interface of the source tree has a float constant, a string constant, or an operator other than the unary `-` in a constant. With names that no interface has, they look like this:
```c
const uint32_t MAX_TRACKS = 1 << 6;
const double FULL_GAIN = 1.0;
const double LOW_GAIN = FULL_GAIN * 0.25;
const string DEFAULT_LANGUAGE = "en-US";
```
- **R6.12** A constant declaration consists of `const`, a type, an upper-case name, `=`, a constant expression and `;`. A constant MUST NOT be declared twice.
- **R6.13** The type MUST be an integer type, a float type or `string`. An integer type or a float type MAY be written as the name of a typedef (6.10) that names it, directly or through other typedefs: `runtime` declares `typedef uint32_t Handle;` and then `const Handle INVALID_HANDLE = 0;`. The constant then has the type that the typedef names. The type decides what the constant expression is:

| Type | Constant expression | May contain |
|---|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t` | an *integer constant expression* | integer literals; names of earlier integer constants and enumerators; the operators unary `-`, `*`, `+`, `-`, `<<` and `\|`; parentheses |
| `float`, `double` | a *float constant expression* | numbers; names of earlier integer and float constants; the operators unary `-`, `*`, `+` and `-`; parentheses |
| `string` | a string literal | — |

  Operators have their C precedence. There is no division.
- **R6.14** An integer literal is written in decimal, with no suffix. A literal other than `0` MUST NOT start with `0`. There are no hexadecimal literals.
- **R6.15** The value of an integer constant expression is computed exactly, as a mathematical integer. A shift count MUST be from 0 to 63. `|` takes a negative operand in its two's-complement form, with as many bits as the operands need: `-1 | 1` is −1.
- **R6.16** The value of an integer constant MUST fit its declared type.
- **R6.17** A number is written in decimal, with an optional fraction, and no exponent or suffix: `1`, `0.25`. The digits before the fraction follow R6.14: unless they are the one digit `0`, they MUST NOT start with `0`. So `00.25` is not a number, and the IDL generator's message for it cites R6.14. A float constant expression is computed in 64-bit IEEE 754 arithmetic, in the order written. An integer constant used in it is converted first. The result is rounded to the nearest value of the declared type, and that value MUST be finite.
- **R6.18** A string literal is in double quotes and contains printable ASCII characters. It has no escape sequences, so it can't contain `"` or `\`.
- **R6.19** A constant has no presence on the wire. The IDL generator computes its value, and each side gets it as a named constant of its declared type. For a type that is written as a typedef, that is the integer type or the float type that the typedef names: the generated constant is declared with that type, not with the alias. So `INVALID_HANDLE` of `runtime` (4.7) is generated as a constant of the type `uint32_t`. Inside IDL files, an integer constant MAY be used in other integer and float constants, in enumerator values and as the size of a fixed-size array. A float constant MAY be used in other float constants.

### 6.6 Arrays
| Kind | Syntax | Meaning |
|---|---|---|
| variable-length array | `ARRAY(T)` | any number of elements of type `T`; the count travels with the value |
| fixed-size array | `ARRAY(T, N)` | exactly `N` elements of type `T` |

Two fields of `SampleInfo` in `drm.widl`, and one of `ColorMetadata` in `media.widl`:
```c
ARRAY(uint8_t) initialization_vector;
ARRAY(SubSampleMapping) subsample_mapping;
ARRAY(float, 12) custom_primary_matrix;
```
The first is byte data, the second is any number of structs, and the third is exactly 12 floats.
- **R6.20** An array type is written as `ARRAY(T)` or `ARRAY(T, N)`, directly where it is used or in a typedef (6.10).
- **R6.21** The element type `T` MUST be one that this table allows for the kind of array:

| Element type | `ARRAY(T, N)` fixed-size | `ARRAY(T)` variable-length |
|---|---|---|
| `uint8_t` | ✓ | ✓ |
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, `double` | ✓ | ✓ |
| `bool`, an enum | ✓ | ✓ |
| a plain struct | ✓ | ✓ |
| a fixed-size array | ✓ | ✓ |
| `string` | — | ✓ |
| a variable-length array | — | ✓ |
| an indirect struct | — | ✓ |
| an optional type (6.13) | — | — |
| a callback type, `void` | — | — |

  A typedef counts as the type it names. Byte data is declared as `ARRAY(uint8_t)`. Arrays may be nested, as in `ARRAY(ARRAY(uint8_t))`; R6.43 recommends giving the inner array a name. The `*` form of `ARRAY(T)` allows fewer element types (6.9).

**Why the two kinds differ** *(informative)*
- A fixed-size array is stored inline, as `N` elements back to back. Its elements have to be self-contained, so that the array has a fixed size and can be copied as plain bytes. That rules out strings and anything else that refers to data stored elsewhere.
- A variable-length array already refers to elements stored elsewhere, so those elements can refer onward. That is what allows `ARRAY(string)` and `ARRAY(ARRAY(uint8_t))`.

**Fixed-size arrays**
- **R6.22** The size `N` MUST be an integer constant expression (6.5) with a value of at least 1.
- **R6.23** A fixed-size array is a plain type. It holds its `N` elements in order, with nothing else.

**Variable-length arrays**
- **R6.24** A variable-length array is an indirect type. It is represented as an address and an element count, `{ptr, count}`. What the address refers to depends on where the value appears:

| Where the value appears | What it refers to | Who may change the elements |
|---|---|---|
| an import parameter, or a field of a struct passed to an import | elements in the guest's memory | nobody, except that the host may write to a `*` parameter (6.9) |
| an export or callback parameter, or a field of a struct passed to one | elements the host holds, which are copied into the guest's memory for the call | nobody |

- **R6.25** A value with `count` 0 is empty, whatever its `ptr`. There is no "absent" array distinct from the empty one.

### 6.7 Strings
`string` is text: a sequence of bytes that is valid UTF-8. It has a length in bytes and is not NUL-terminated.
- **R6.26** A `string` is represented and passed as an `ARRAY(uint8_t)` is: an address and a length in bytes, `{ptr, len}`. R6.24 and R6.25 apply to it.
- **R6.27** The sender guarantees that a `string` is valid UTF-8, and the receiver does not check it:
  - **Guest to host:** Rust text is valid UTF-8 by construction, so the guest binding sends it as it is.
  - **Host to guest:** host code MUST pass only valid UTF-8 to an export or a callback. This covers export and callback arguments, and strings inside structs and arrays. The host binding sends the bytes as they are: it does not check them, and does not change them.

  *Informative.* The guest binding builds Rust text from received bytes without checking them (`from_utf8_unchecked`). If host code sent invalid text, the guest's behaviour would be undefined, inside the guest's sandbox only. Text that comes from outside the host's own code, such as a URL, a file name or a message from the platform, is not valid by construction: host code has to check or repair it before it passes it on, or the interface declares it as `ARRAY(uint8_t)` (R6.28). The C++ support code checks every string in builds that have DCHECKs enabled (R16.25).
- **R6.28** Data whose bytes must arrive unchanged, such as ids, tokens and media data, MUST be declared `ARRAY(uint8_t)`, not `string`.

### 6.8 Structs
From `cobalt/wasm/idl/media.widl`:
```c
// The audio configuration of one audio output.
struct AudioConfiguration {
  // UNKNOWN if the device can't tell.
  AudioConnector connector;
  // The latency of audio over this output that is to be expected, in
  // microseconds. 0 if the device can't tell.
  int64_t latency;
  // The audio coding that this connection uses.
  AudioCodingType coding_type;
  // How many audio channels this output supports now. 0 if the device can't
  // tell: the caller can then assume stereo.
  int32_t number_of_channels;
};
```
- **R6.29** A struct declaration consists of `struct`, the struct's name, its fields in braces, and `;`. The name is written once. It is then used as a type on its own: the IDL does not write `struct` before it.
- **R6.30** A struct MUST have at least one field. Each field has a type and a name.
- **R6.31** A field's type MUST be a scalar type, `string`, an array type, an optional type (6.13) or a struct. A field MUST NOT have a callback type, `uint8_t`, `void` or a `*`.
- **R6.32** A struct's body contains only fields of the form `<type> <name>;`. To use a struct or an enum as a field's type, declare it first, on its own, and then name it. The field's bytes are stored inside the containing struct.
- **R6.33** A struct MUST NOT refer to itself: its name MUST NOT be used inside its own body, not even as the element type of an array or as the type in an `OPTIONAL` (6.13). Structs can't refer to each other in a cycle either, because a name must be declared before it is used (R4.13).
- **R6.34** Fields are stored in the order written. Each field starts at the first offset, at or after the end of the field before it, that is a multiple of the field's alignment (6.12). The struct's size is then rounded up to a multiple of the struct's alignment. The bytes that this skips are *padding*.

  *Example.* In `AudioConfiguration` above, `connector` is an enum, with 4 bytes at offset 0. `latency` has the alignment 8, so it is at offset 8, and the offsets 4 to 7 are padding. `coding_type` is at offset 16 and `number_of_channels` at offset 20. The size is 24, a multiple of 8, with no padding at the end. The generated `cobalt/wasm/gen/host/media_host.h` states these numbers in its `static_assert`s.
- **R6.35** Padding is automatic. An author never declares it: the IDL generator works out the layout, and the C++ and Rust structs that it generates have exactly this layout, padding included. Padding bytes carry no information: their values are unspecified, and a receiver MUST ignore them.

### 6.9 The `*` form
A `*` after the type of an import parameter lets the host change the data that the guest passes in that parameter.
From `system.widl`, `player.widl` and `drm.widl`, in `cobalt/wasm/idl/`:
```c
MODULE_IMPORT void monotonic_time(Timestamp* time);
MODULE_IMPORT void get_info(Handle player, Info* info);
MODULE_IMPORT int32_t get_metrics(Handle drm_system, ARRAY(uint8_t)* metrics);
```
`time` and `info` are values that the host sets, and `metrics` is a buffer that the host fills.
- **R6.36** `*` MUST be written only after the type of an import parameter. A field, an array element, the type in an `OPTIONAL` (6.13), a result, a typedef declaration, and a parameter of an export or of a callback type MUST NOT have a `*`.
- **R6.37** The type before the `*` MUST be one that this table allows. The table also says what the parameter is:

| Type before `*` | Takes `*`? | The parameter is |
|---|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, `double` | ✓ | a *value* that the host may change (R6.38) |
| `bool` | ✓ | a value that the host may change |
| an enum | ✓ | a value that the host may change |
| a plain struct | ✓ | a value that the host may change |
| `ARRAY(T, N)` | ✓ | a value that the host may change |
| `ARRAY(uint8_t)` | ✓ | a *buffer* that the host may read and change in place (R6.39) |
| `ARRAY(T)` with plain elements: a scalar type, a plain struct or a fixed-size array | ✓ | a buffer that the host may read and change in place |
| `string` | — | |
| `ARRAY(string)` | — | |
| `ARRAY(ARRAY(T))`: a variable-length array inside a variable-length array | — | |
| `ARRAY(S)` where `S` is an indirect struct | — | |
| an indirect struct | — | |
| an optional type (6.13) | — | |
| a callback type | — | |
| `void` | — | |

  A typedef takes `*` as the type it names does.
- **R6.38** *Values.* The host receives the value the guest stored and may change it. The value it has when the function returns replaces the guest's value, whatever the function's result.
- **R6.39** *Buffers.* The guest passes a buffer in its memory: a number of elements, which the guest decides.
  - The host MAY read the buffer's elements, and MAY change them in place.
  - The host can't change the buffer's size, and MUST NOT read or write outside it.
  - How many elements the host wrote, and what happens when the buffer is too small, are up to the function. Usually its result gives a count: the number written, or the number that was needed. For example, the result of `get_metrics` above is the size of the metrics in bytes. If the buffer is smaller than that, the host writes nothing, and the app calls again with a buffer of that size.

  *Informative.* `string` does not take `*`. A `string` has to be valid UTF-8 over its whole length (6.7), and a buffer that the host has only partly filled can't promise that: the bytes after the new text are left over from before, and the new text can end in the middle of an old character. So text that the host writes is passed as bytes, in an `ARRAY(uint8_t)*` buffer, and the guest turns the bytes that were written into text.
- **R6.40** The guest MUST NOT pass a `*` argument whose memory overlaps another argument of the same call.

### 6.10 Typedefs
From `runtime.widl`, `system.widl` and `drm.widl`, in `cobalt/wasm/idl/`:
```c
typedef uint32_t Handle;
typedef int64_t Timestamp;
typedef ARRAY(uint8_t) KeyId;
```
- **R6.41** A typedef gives a name to an integer type, a float type, `bool`, an array type, or another typedef. It MUST NOT name `string`, a struct, an enum, a callback type, an optional type (6.13), `uint8_t` or `void`.
- **R6.42** A typedef is an alias. It has the representation of the type it names, and can be used wherever that type can, including with `*` (6.9) and as the type of a constant (R6.13).
- **R6.43** An array type does not need a typedef: it MAY be written directly where it is used, nested to any depth. For readability, the element type of an array SHOULD be written as a name. So an array that is the element of another array SHOULD be given a name with a typedef first. For one that is not, the IDL generator gives a warning (G5.5 of the generators document). No interface of the source tree has an array whose elements are arrays. With names that no interface has, it looks like this:
  ```c
  typedef ARRAY(uint8_t, 16) Uuid;

  ARRAY(Uuid) uuids                    // recommended
  ARRAY(ARRAY(uint8_t, 16)) uuids      // allowed, with a warning: harder to read
  ```

### 6.11 Callback types
From `system.widl` and `player.widl`, in `cobalt/wasm/idl/`, and from the example `app.widl` (10.2):
```c
typedef void TimerCallback();
typedef void StatusCallback(Handle player, State state);
typedef void ErrorCallback(Handle player, Error error, string message);
typedef bool ReadyCallback();
```
A callback type is declared with `typedef`, the result type, the callback type's name, and the parameters in parentheses. It describes a function that the guest provides as a closure. The guest registers the closure and passes it to an import. The host may then call it any number of times, until the guest drops it.
- **R6.44** The result MUST be `void` or a scalar type: an integer type, a float type, `bool` or an enum.
- **R6.45** The parameters follow the rules for export parameters (7.2).
- **R6.46** A callback type MUST be used only as the type of an import parameter. It MUST NOT be a field, an array element, a result, a parameter of an export or of another callback type, or used with `*`.
- **R6.47** A callback argument always refers to a callback the guest has registered. There is no "no callback" value.

*Informative.* Whether a callback type's arguments reach the guest as Wasm values or in the payload follows from its parameters (R13.9). It changes nothing in how the type is declared or used.

### 6.12 Sizes and alignments
| Type | Size in bytes | Alignment |
|---|---|---|
| `int32_t`, `uint32_t`, `float`, enum | 4 | 4 |
| `int64_t`, `uint64_t`, `double` | 8 | 8 |
| `uint8_t`, `bool` | 1 | 1 |
| `string`, `ARRAY(T)` | 8 | 4 |
| `OPTIONAL(T)` | 4 | 4 |
| `ARRAY(T, N)` | `N` × size of `T` | alignment of `T` |
| struct | the end of its last field, rounded up to a multiple of the struct's alignment (R6.34) | the largest alignment of its fields |
| typedef | as the type it names | as the type it names |

These are sizes in memory. As a parameter or a result, a `bool` is a 32-bit value (6.3).

- **R6.48** The size of a struct or a fixed-size array MUST be less than 2³² bytes.

Part III defines the byte layout that follows from this table.

### 6.13 Optional values
`OPTIONAL(T)` is a value of the type `T` that need not be there: one `T`, or none.
From `player.widl`, in `cobalt/wasm/idl/`:
```c
// An audio sample: a whole audio frame.
struct AudioSample {
  // ...
  // What decrypts the sample. There is none if the sample is not encrypted.
  OPTIONAL(drm::SampleInfo) drm_info;
};
```
- **R6.49** An optional type is written as `OPTIONAL(T)`, directly where it is used.
- **R6.50** The type `T` MUST be a struct, plain or indirect, or a fixed-size array. A typedef counts as the type it names. `T` MUST NOT be a scalar type, `string`, a variable-length array, another optional type, a callback type, `uint8_t` or `void`.

  *Informative.* A `string` and a variable-length array need no optional form: one that is empty says that there is none (R6.25). A struct and a fixed-size array have no empty value, so they have this one.
- **R6.51** An optional type is an indirect type (6.1). Its value is the address of a `T`, or 0 if there is none (11.5). So a struct that has a field of an optional type is an indirect struct. What the address refers to, and that nobody may change it, is as R6.24 says for the elements of a variable-length array.

An optional type can be the type of a parameter, of an import, of an export or of a callback type, and of a field. It can't be an array element (R6.21), a result (R6.44, R7.2, R7.8), or the type that a typedef names (R6.41), and it takes no `*` (R6.37). Chapter 8 has the table.

### 6.14 Types at a glance (informative)
Parts IV and V define these mappings, including the small differences between imports and exports.

| IDL type | Host (C++) | Guest (Rust) |
|---|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, `double` | the same type | `i32`, `u32`, `i64`, `u64`, `f32`, `f64` |
| `bool` | `bool` | `bool` |
| enum | a generated enum, and its `IsValid` | a generated struct that holds a `u32`, with a constant for each enumerator |
| typedef | a type alias | a type alias |
| `T*` (scalar) | `T*` | `&mut T` |
| `string` | `std::string_view` | `&str` |
| `ARRAY(T)` / `ARRAY(T)*` | `base::span<const T>` / `base::span<T>` | `&[T]` / `&mut [T]` |
| `ARRAY(T, N)` / `ARRAY(T, N)*` | `const std::array<T, N>&` / `std::array<T, N>*` | `&[T; N]` / `&mut [T; N]` |
| plain struct `S` / `S*` | `const S&` / `S*` | `&S` / `&mut S` |
| indirect struct `S` | where the host receives it: `const guest::S&`, the struct as it is in the guest's memory. Where the host sends it: a generated struct that borrows its data (R16.9). | a generated struct that borrows its data |
| `OPTIONAL(T)` | a parameter: `const T*`, which is null if there is none. A field: a `std::optional<T>` where host code fills the struct, and a `guest::optional<const T>` where it reads the struct in the guest's memory (R16.10). | `Option<&T>` |
| callback type | a `base::RepeatingCallback` | a generated type that wraps the closure |

For byte data, `T` is `uint8_t`: `ARRAY(uint8_t)` is `base::span<const uint8_t>` on the host and `&[u8]` in the guest. A typedef of a variable-length array has no alias on either side: the generated code writes the type that it names (R16.9, R17.8). Inside a struct or an array that the host receives, a string is a `guest::string_view` and an array a `guest::span<const T>`: the pair as it is in the guest's memory, which host code reads with `get()` (R16.10, R16.36). The Rust guest binding has the pair there too: a string is a `Str` and an array a `Slice<T>` (R17.9). An optional value is a `guest::optional<const T>` there: the address as it is in the guest's memory, which host code reads with `get()` too.

## 7. Declarations

### 7.1 Imports
From `system.widl` and `media.widl`, in `cobalt/wasm/idl/`:
```c
MODULE_IMPORT void monotonic_time(Timestamp* time);
MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
                               TimerCallback callback);
MODULE_IMPORT void cancel_timer(Handle timer);
MODULE_IMPORT bool can_change_type(string current_mime, string new_mime);
MODULE_IMPORT int32_t get_audio_output_count();
```
An import is a function that the guest module imports and the host implements. The guest calls it on the instance's thread, and the host's implementation runs before the call returns.
- **R7.1** An import declaration MUST start with `MODULE_IMPORT`.
- **R7.2** The result MUST be `void` or a scalar type: an integer type, a float type, `bool` or an enum.
- **R7.3** A function with no parameters is declared with empty parentheses, `()`. `(void)` MUST NOT be used.
- **R7.4** Each parameter MUST have one of these forms:

| Form | Type | Meaning |
|---|---|---|
| `T name` | any scalar type | a value |
| `T name` | `string`, an array type or a struct | data the host reads during the call |
| `OPTIONAL(T) name` | a struct or a fixed-size array (6.13) | data the host reads during the call, if there is any |
| `T name` | a callback type | a callback the guest has registered |
| `T* name` | a type that takes `*` (6.9) | data the host reads and may change |

- **R7.5** A parameter without `*` is read-only: the host can't change the guest's copy.
- **R7.6** A function declaration MUST NOT use `const`, `**`, any other pointer form, a variable number of arguments, or a default value. A function name is declared once: there are no overloads.

*Informative.* When the host binding finds a fault in a call to an import, and on a dead instance, the import returns the zero value of its result type (R15.2, R15.5).

### 7.2 Exports
The interfaces of the source tree declare no export, other than the run functions of `runtime` (4.7). From the example `app.widl` (10.2):
```c
MODULE_EXPORT void on_suspend(bool will_resume);
MODULE_EXPORT bool on_deep_link(string url);
```
An export is a function that the guest module exports: the guest implements it. The host calls it by name, on the instance's thread.
- **R7.7** An export declaration MUST start with `MODULE_EXPORT`.
- **R7.8** The result MUST be `void` or a scalar type: an integer type, a float type, `bool` or an enum.
- **R7.9** A function with no parameters is declared with empty parentheses, `()`. `(void)` MUST NOT be used.
- **R7.10** Each parameter MUST be a scalar type, `string`, an array type, an optional type or a struct. All parameters are read-only: an export MUST NOT have a `*` parameter or a parameter of a callback type.
- **R7.11** R7.6 applies to exports too.
- **R7.12** A guest module MUST define every export declared in the IDL files it is built from. (See chapter 9.)

### 7.3 Callbacks
A callback type is declared as a type (6.11) and needs no marker. The host calls a callback the way it calls an export, and the same parameter and result rules apply. The functions that carry callback arguments between host and guest, `take` and the run functions, are declared in the `runtime` interface (4.7). Part III defines what they do.

### 7.4 Rules common to all functions
- **R7.13** The receiver of a `string`, array or struct argument MUST NOT use it after the call returns. It copies what it needs to keep.
- **R7.14** Imports, exports and callbacks run on the instance's thread. Section 3.2 says when each may be called.
- **R7.15** While an import is running, the host MUST NOT call an export or run a callback. It does so later, from a task on the instance's thread. So at most one call from host to guest is in progress at any time, and the guest's memory does not change while an import runs.

## 8. Where each type may appear
✓ means allowed; — means not allowed. A typedef may appear wherever the type it names may.

| Type | Import parameter | Import parameter with `*` | Result | Export or callback parameter | Struct field | Element of `ARRAY(T, N)` | Element of `ARRAY(T)` |
|---|---|---|---|---|---|---|---|
| `void` | — | — | ✓ | — | — | — | — |
| integer and float types | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `bool`, enum | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `uint8_t` | — | — | — | — | — | ✓ | ✓ |
| `string` | ✓ | — | — | ✓ | ✓ | — | ✓ |
| `ARRAY(T, N)` | ✓ | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| `ARRAY(T)` | ✓ | ✓ (elements `uint8_t` or plain) | — | ✓ | ✓ | — | ✓ |
| plain struct | ✓ | ✓ | — | ✓ | ✓ | ✓ | ✓ |
| indirect struct | ✓ | — | — | ✓ | ✓ | — | ✓ |
| optional type | ✓ | — | — | ✓ | ✓ | — | — |
| callback type | ✓ | — | — | — | — | — | — |

- **R8.1** A type MUST NOT be used in a position where this table has —.

**Not part of the language.** These C constructs MUST NOT appear in an IDL file:
- `static`, `extern`, `volatile`, `inline`, and `const` anywhere but in a constant declaration (6.5);
- `#define`, and every other preprocessor line except `#include`;
- pointers other than the `*` form of 6.9, including `**`, `void*` and `char*`;
- a pointer with a separate length parameter, and NUL-terminated strings (use `string` or an array type);
- C array declarators (`name[N]`): use `ARRAY(T, N)`;
- unions, bit-fields, anonymous structs and enums, and forward declarations;
- function pointers (`(*name)(…)`): use a callback type;
- global variables, function bodies and variable-argument lists.

## 9. Versioning and compatibility
*Placeholder.* A later revision will define how interfaces change over time, how a guest finds out what a host supports, which exports a guest may leave out, and how the ABI version that `runtime` declares (R4.21) is used. Until then:
- **R9.1** The host and the guest MUST be built from identical IDL files.

## 10. Example files (informative)

### 10.1 `system.widl`
`cobalt/wasm/idl/system.widl` declares the interface `system` of the source tree, which is the main example of this document. It shows a typedef, a callback type, and imports with scalars, a `*` parameter, a callback and a result. This is the whole file, without its licence header:
```c
#include "cobalt/wasm/idl/runtime.widl"

interface system {

// A point in time, in microseconds.
typedef int64_t Timestamp;

// What a timer runs. It has no parameters and no result: whatever it needs
// is in the guest's closure.
typedef void TimerCallback();

// Gives the time on a clock that never goes back and does not jump when the
// clock of the device is set. Its zero is not defined: use it to measure how
// long something takes.
MODULE_IMPORT void monotonic_time(Timestamp* time);

// Gives the time of the wall clock: the time since 1970-01-01 00:00:00 UTC.
// It can jump, in either direction, when the clock of the device is set.
MODULE_IMPORT void wall_time(Timestamp* time);

// Runs `callback` on the instance's thread when at least `delay_ms`
// milliseconds have passed: once, or with `repeat` again and again, with at
// least `delay_ms` between two runs, until the timer is cancelled. The guest
// keeps the callback until it has run, for a timer that runs once, or until
// the timer is cancelled. The result is the handle of the timer.
MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
                               TimerCallback callback);

// Cancels a timer: its callback will not run again. The callback of a timer
// can cancel that timer. It does nothing if the timer has run, for a timer
// that runs once, or is cancelled already.
MODULE_IMPORT void cancel_timer(Handle timer);

}
```
The file includes `runtime.widl`, which is shown in 4.7. `Handle` is declared there. What `system` does not have is shown with declarations of the other interfaces of the source tree, which are `media.widl`, `drm.widl`, `buffer_store.widl` and `player.widl` in the same directory, and with `app.widl` (10.2).

### 10.2 `app.widl`
`app.widl` declares the interface `app`, which is an example for this document and the two others: it is not in the source tree. It shows what no interface of the source tree has: exports other than the run functions of `runtime`, a callback type with a result, and an array of strings. This is the whole file, without its licence header:
```c
#include "cobalt/wasm/idl/runtime.widl"

// An example for the documents of the Cobalt Wasm IDL: it is not in the
// source tree. It has exports of its own, a callback type with a result,
// and an array of strings.
interface app {

// Says whether the app is ready to be shown.
typedef bool ReadyCallback();

// Gives the host the tags of the app.
MODULE_IMPORT void set_tags(ARRAY(string) tags);

// Asks the app whether it is ready, with `callback`.
MODULE_IMPORT void when_ready(ReadyCallback callback);

// The host is about to suspend the app. `will_resume` says whether the host
// expects to resume it.
MODULE_EXPORT void on_suspend(bool will_resume);

// The app was opened with the link `url`. The result says whether the app
// has taken the link.
MODULE_EXPORT bool on_deep_link(string url);

}
```
`ReadyCallback` has the signature `i` (R13.5), and the `runtime.widl` of the source tree has no run function `run_i` (R4.25). So the examples of `app` are generated with a `runtime.widl` that is the one of 4.7 and also declares `MODULE_EXPORT uint32_t run_i(uint32_t id);`. Wherever a document shows `run_i` or `cobalt_runtime_run_i`, it is of this `runtime`, and not of the one of the source tree.

---

# Part III. The wire ABI

Part III defines what crosses between host and guest at the WebAssembly level: how values are laid out in the guest's memory, the name and Wasm type of every import and export, and what happens when the guest breaks a rule. The generated bindings (Parts IV and V) implement all of it. Code that uses a binding never deals with it directly.

A Wasm function type is written `[parameters] -> [results]`, as in `[i32 i64] -> [i32]`.

## 11. Data layout

### 11.1 Memory and addresses
- **R11.1** The guest has one linear memory (R14.1). An *address* is an unsigned 32-bit byte offset into that memory.
- **R11.2** A value of more than one byte is stored little-endian.
- **R11.3** An address is *valid for `n` values of type `T`* if both of these hold. The size and alignment of `T` are those of 6.12, and the arithmetic does not wrap around at 2³².
  - The address is a multiple of the alignment of `T`.
  - The `n` × size-of-`T` bytes that start at the address lie inside the memory, as it is when the check is made.

### 11.2 Values in memory
- **R11.4** A value stored in memory has the size and alignment of 6.12, and these bytes:

| Type | Bytes |
|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t` | the integer; signed types use two's complement |
| `float`, `double` | the IEEE 754 binary32 or binary64 value |
| `bool` | one byte: 0 or 1 (6.3) |
| enum | a `uint32_t`: the enumerator's value |
| `uint8_t` | one byte |
| `ARRAY(T, N)` | its `N` elements in order, with no bytes between them |
| struct | its fields, at the offsets R6.34 gives |
| `string`, `ARRAY(T)` | a *pair* (11.3) |
| `OPTIONAL(T)` | an address (11.5) |

### 11.3 Pairs
In memory, a `string` or a variable-length array is a *pair* of two `uint32_t` words. Its bytes or elements, the pair's *data*, are stored elsewhere.

| Offset | Word | Content |
|---|---|---|
| 0 | address | the address of the first byte or element |
| 4 | count | the number of bytes (`string`) or elements (`ARRAY(T)`) |

- **R11.5** The data of a pair is its elements in order, with no bytes between them, each laid out as 11.2 says. For a `string` the elements are bytes. An element may itself be, or contain, a pair: data nests to any depth.
- **R11.6** If the count is not 0, the address MUST be valid for `count` values of the element type. In a payload the bytes or elements are in the payload too (R13.11).
- **R11.7** If the count is 0, the address word carries no information. The sender MAY store any value in it, and the receiver MUST NOT use it. A payload is the one exception: there the host stores an address that is not 0 and is aligned (R13.11). The guest still reads nothing at it.

### 11.4 Values in Wasm calls
- **R11.8** A value passed as a Wasm parameter or result has this Wasm type:

| Value | Wasm type |
|---|---|
| `int32_t`, `uint32_t`, `bool`, enum | `i32` |
| `int64_t`, `uint64_t` | `i64` |
| `float` | `f32` |
| `double` | `f64` |
| an address, a count, a size, a callback id | `i32`, read as unsigned |

- **R11.9** A function whose result is `void` has no Wasm result. Any other function has one Wasm result, of the type R11.8 gives.

### 11.5 Optional values
In memory, a value of the type `OPTIONAL(T)` is one `uint32_t` word: an address. The `T` itself, if there is one, is stored elsewhere.

| Offset | Word | Content |
|---|---|---|
| 0 | address | the address of the `T`, or 0 if there is none |

- **R11.10** If there is a value, the word MUST be its address, which MUST be valid for one value of the type `T` (R11.3) and MUST NOT be 0. If there is none, the word MUST be 0. So no `T` that an `OPTIONAL` names is stored at the address 0.
- **R11.11** The `T` is laid out as 11.2 says. It may itself hold pairs and addresses: data nests to any depth, as in R11.5. In a payload the `T` is in the payload too (R13.11).

## 12. Imports

### 12.1 Names
- **R12.1** Each import declared in an interface is one Wasm function import of the guest module. Its import namespace is `cobalt_<interface>`, where `<interface>` is the name of its interface. Its name is the function's declared name. So `get_info` in the interface `player` is the import `get_info` in the namespace `cobalt_player`, written `cobalt_player.get_info` below. This is how Wasm tools show an import: the namespace, a dot, and the name. The dot is not part of either string.

*Informative.* An import's Wasm name is not the name its function has in the generated C++ and Rust code (R5.13). The generated name is one string that carries the interface name. A Wasm import has two strings, and the same information is split over them. For an export, which has a single string, the Wasm name and the generated name are the same (R13.1).

| Declared | Wasm name | Name in the generated C++ and Rust code |
|---|---|---|
| the import `get_info`, in `player` | `get_info` in the namespace `cobalt_player`, written `cobalt_player.get_info` | `cobalt_player_get_info` |
| the import `take`, in `runtime` | `take` in the namespace `cobalt_runtime`, written `cobalt_runtime.take` | `cobalt_runtime_take` |

### 12.2 Parameters and results
- **R12.2** Each parameter becomes one or two Wasm parameters. They appear in the order of the IDL parameters.

| IDL parameter | Wasm parameters | Meaning |
|---|---|---|
| a scalar type | one value (R11.8) | the value |
| `string` | `i32`, `i32` | the two words of a pair (11.3): address, length in bytes |
| `ARRAY(T)` | `i32`, `i32` | the two words of a pair: address, element count |
| `ARRAY(T, N)` | `i32` | the address of the array |
| a struct | `i32` | the address of the struct |
| `OPTIONAL(T)` | `i32` | the address of the `T`, or 0 if there is none (11.5) |
| a callback type | `i32` | a callback id (13.2) |
| `T*`, a value (R6.38) | `i32` | the address of the value (12.4) |
| `ARRAY(T)*`, a buffer (R6.39) | `i32`, `i32` | the address of the buffer, and its element count (12.4) |

  The table has no row for the `*` forms that R6.37 does not allow: `string`, an indirect struct, a variable-length array whose elements are not plain, and a callback type. These never reach the wire.
- **R12.3** The result follows R11.9.

*Examples, from `system.widl` (10.1) and from `media.widl`, `drm.widl`, `buffer_store.widl` and `player.widl`, in `cobalt/wasm/idl/`.*

| Declaration | Import | Wasm type |
|---|---|---|
| `Handle set_timer(uint32_t delay_ms, bool repeat, TimerCallback callback)` | `cobalt_system.set_timer` | `[i32 i32 i32] -> [i32]` |
| `void monotonic_time(Timestamp* time)` | `cobalt_system.monotonic_time` | `[i32] -> []` |
| `bool can_change_type(string current_mime, string new_mime)` | `cobalt_media.can_change_type` | `[i32 i32 i32 i32] -> [i32]` |
| `void close_session(Handle drm_system, ARRAY(uint8_t) session_id)` | `cobalt_drm.close_session` | `[i32 i32 i32] -> []` |
| `int32_t get_metrics(Handle drm_system, ARRAY(uint8_t)* metrics)` | `cobalt_drm.get_metrics` | `[i32 i32 i32] -> [i32]` |
| `uint32_t add_buffers(Handle buffer_store, ARRAY(Buffer) buffers, ARRAY(BufferId)* ids)` | `cobalt_buffer_store.add_buffers` | `[i32 i32 i32 i32 i32] -> [i32]` |
| `void update_audio_stream_info(Handle player, media::AudioStreamInfo stream_info)` | `cobalt_player.update_audio_stream_info` | `[i32 i32] -> []` |
| `void seek(Handle player, int64_t seek_to_timestamp)` | `cobalt_player.seek` | `[i32 i64] -> []` |
| `bool set_playback_rate(Handle player, double playback_rate)` | `cobalt_player.set_playback_rate` | `[i32 f64] -> [i32]` |
| `void get_info(Handle player, Info* info)` | `cobalt_player.get_info` | `[i32 i32] -> []` |

### 12.3 Data passed by address
- **R12.4** Every address the guest passes MUST be valid (R11.3):
  - the address of a struct or of a fixed-size array, for one value of that type;
  - the address of a `string` or `ARRAY(T)` parameter, as R11.6 and R11.7 say for a pair;
  - the address in every pair inside that data whose count is not 0, at every depth (R11.6);
  - the address of an optional value, if it is not 0, for one value of its type (R11.10): that of an `OPTIONAL(T)` parameter, and that of every optional value inside that data, at every depth.
- **R12.5** The guest MUST leave the data in place and unchanged until the import returns.

*Example.* A call to `cobalt_player.write_audio_samples`, declared in `player.widl` as `WriteResult write_audio_samples(Handle player, ARRAY(AudioSample) samples)`, writes one encrypted sample. Its Wasm parameters are the handle of the player, the address of the array, here 0x11000, and the count, 1. The bytes of the sample are not in the call: they are in a buffer of a buffer store, which the sample names by its id, here 0x100003. An `AudioSample` is 40 bytes:

| Offset | Size | Field | Content |
|---|---|---|---|
| 0 | 4 | `buffer` | 0x100003 |
| 4 | 4 | padding | unused |
| 8 | 8 | `timestamp` | 1000000 |
| 16 | 8 | `discarded_duration_from_front` | 0 |
| 24 | 8 | `discarded_duration_from_back` | 0 |
| 32 | 4 | `drm_info`: address | 0x11028 |
| 36 | 4 | padding | unused |

`drm_info` is an `OPTIONAL(drm::SampleInfo)`: the address of the `SampleInfo`, at 0x11028. For a sample that is not encrypted it is 0. A `SampleInfo` is 36 bytes:

| Offset | Size | Field | Content |
|---|---|---|---|
| 0 | 4 | `encryption_scheme` | 0, which is `AES_CTR` |
| 4 | 4 | `encryption_pattern.crypt_byte_block` | 0 |
| 8 | 4 | `encryption_pattern.skip_byte_block` | 0 |
| 12 | 4 | `initialization_vector`: address | 0x11050 |
| 16 | 4 | `initialization_vector`: count | 16 |
| 20 | 4 | `key_id`: address | 0x11060 |
| 24 | 4 | `key_id`: count | 16 |
| 28 | 4 | `subsample_mapping`: address | 0x11070 |
| 32 | 4 | `subsample_mapping`: count | 1 |

The initialization vector and the key id, 16 bytes each, are at 0x11050 and 0x11060. The one `SubSampleMapping`, 8 bytes, is at 0x11070. 0x11000 is a multiple of 8, the alignment of an `AudioSample`, and 0x11028 and 0x11070 are multiples of 4, the alignment of a `SampleInfo` and of a `SubSampleMapping`. The call passes the address of the array as a Wasm value, and the data holds four more: that of the `SampleInfo`, and those of the pairs inside it. All five have to be valid (R12.4). The id of the buffer is a number, and not an address: R12.4 says nothing of it.

### 12.4 Modifier `*` on parameters
A parameter with `*` is either a value or a buffer (R6.37). The two are passed differently.

**Values**
- **R12.6** A `*` parameter that is a value (R6.37) is passed as its address, which MUST be valid for one value of the type. The guest stores the value there before the call. When the import returns, the bytes there hold the value the host left (R6.38).

**Buffers**
- **R12.7** A `*` parameter that is a buffer (R6.37) is passed as an `ARRAY(T)` parameter is: the address of the buffer and its element count (R12.2). The address MUST be valid for that many elements, unless the count is 0 (R11.7).
- **R12.8** During the call, the host MAY read and change the buffer's elements. When the import returns, the buffer holds what the host left.

*Example.* The guest calls `cobalt_drm.get_metrics`, declared in `drm.widl` as `int32_t get_metrics(Handle drm_system, ARRAY(uint8_t)* metrics)`, with a 256-byte buffer. Its Wasm type is `[i32 i32 i32] -> [i32]`.

| Parameter | Value | Meaning |
|---|---|---|
| 1 | 0x10000 | `drm_system`: the handle |
| 2 | 0x3000 | `metrics`: the address of the buffer |
| 3 | 256 | `metrics`: the number of bytes in the buffer |

The host writes the 180 bytes of the metrics at 0x3000 and returns 180. The other 76 bytes of the buffer are not touched, and the guest uses only the first 180. That the result is the size of the metrics, and that the host writes nothing into a buffer that is smaller than that, is this function's own convention (R6.39). To ask for the size alone, the guest passes a count of 0: the address then carries no information (R11.7).

### 12.5 What the host binding checks
- **R12.9** The host binding MUST check that the bytes at every address that it reads or writes lie inside the guest's memory (R11.3), when it reads or writes them:
  - *The address of an argument* (R12.4, R12.6, R12.7) is checked before the host's function is called. If the check fails, the call is a fault (chapter 15), and the host's function is not called. The address 0 of an optional argument is not checked: it says that there is no value (R11.10).
  - *An address that is stored in memory*, in the pair of a string or an array, or in an optional value, inside a struct or an array, is checked when host code reads what it refers to (R16.36). If the check fails, that is a fault inside the host's function (R15.2), and host code gets an empty string or array, or no value. An address that host code never reads is not checked.

  A check that fails is a bug of the guest: a guest that is built with the generated binding gives no such address. It is a fault (R15.1): the host logs an error and reports the fault.

  That an address is a multiple of the alignment of its type is not checked in every build. A build with `DCHECK`s on `DCHECK`s it, with the alignment that the host's compiler gives the type: for a 64-bit number on 32-bit x86 that is 4, where 6.12 has 8. Another build reads and writes the data where it is, which is undefined behaviour of the host for a type that is aligned to more than 1: the host trusts the guest to keep R11.3, as a guest that is built with the generated binding does (R17.30).
- **R12.10** In a build with `DCHECK`s on, the host binding `DCHECK`s (R16.43) that every enum value that the guest passes to an import is declared (`IsValid`, R16.9). This covers a scalar argument, and an argument that is a plain struct, a fixed-size array or an array of plain elements, with the fields and the elements inside it at every depth. It covers an optional argument that names a plain struct or a fixed-size array, if there is a value. It does not cover what the host binding gives to host code without looking inside: an indirect struct, and an array whose elements are not plain (R16.35). It does not cover a `*` value either, which the host reads in place (R16.17, R16.18), or the result of an export or a callback, which is the zero value of R15.4 on a dead instance. In a build without `DCHECK`s, the host binding does not check enum values, and an undeclared one is undefined behaviour of the host: the host trusts the guest to keep R6.10.
- **R12.11** The host binding does not check:
  - `bool` values (R6.4);
  - enum values, except with the `DCHECK` of R12.10;
  - that an address is a multiple of the alignment of its type (R11.3), except with the `DCHECK` of R12.9;
  - that a `string` from the guest is valid UTF-8 (R6.27);
  - that `*` arguments don't overlap other arguments (R6.40);
  - padding bytes (R6.35);
  - callback ids (R13.4).

## 13. Exports and callbacks

### 13.1 Named exports
- **R13.1** Each export declared in an interface is one Wasm function export of the guest module. Its name is `cobalt_<interface>_<name>`: the text `cobalt_`, the name of its interface, an underscore, and the function's declared name. Two exports can't have the same name (R5.14). Its Wasm parameters follow 13.3, and its result R11.9.

*Examples. `app` is the example interface of 10.2: in the source tree only `runtime` declares exports, which are its run functions (4.7).*

| Interface | Declaration | Export | Wasm type |
|---|---|---|---|
| `app` | `void on_suspend(bool will_resume)` | `cobalt_app_on_suspend` | `[i32] -> []` |
| `app` | `bool on_deep_link(string url)` | `cobalt_app_on_deep_link` | `[i32] -> [i32]` (the parameter is the payload size) |
| `runtime` | `void run_vi(uint32_t id, uint32_t a0)` | `cobalt_runtime_run_vi` | `[i32 i32] -> []` |

*Informative.* Imports and exports are named differently because WebAssembly stores two strings for an import and only one for an export. An import keeps the interface and the function in separate strings (R12.1). An export has to fit both into its one string, so they are joined. The result is the same text as the function's name in the generated C++ and Rust code (R5.13): `on_suspend` in the example interface `app` (10.2) is `cobalt_app_on_suspend` in the guest module, in C++ and in Rust.

### 13.2 Callbacks
**Callback ids**
- **R13.2** The guest passes a callback to an import as a *callback id*: an `i32` that the guest chooses. A callback id MUST NOT be 0.
- **R13.3** The guest MUST NOT give the same id to two callbacks that are in use at the same time, whatever their callback types.
- **R13.4** The guest decides how long an id stays in use. The host is not told when the guest drops a callback, and can't check an id.

**Signatures and run functions**
- **R13.5** A callback type's *signature* is a string of letters: one for its result, then one for each of its Wasm parameters (13.3) in order, the payload size included.

| Letter | Stands for |
|---|---|
| `v` | no result (first letter only) |
| `i` | `i32` |
| `j` | `i64` |
| `f` | `f32` |
| `d` | `f64` |

- **R13.6** For each signature, the `runtime` interface declares one *run function*, `run_<signature>` (R4.25). It is an export, so the guest module exports it as `cobalt_runtime_run_<signature>` (R13.1). Its Wasm parameters are the callback id, an `i32`, followed by the Wasm parameters of 13.3. Its result follows R11.9. Callback types with the same signature share a run function. A callback type whose parameters are in the payload (R13.9) has a signature of two letters: its result, then `i` for the payload size.

| Callback type | Signature | Run function | Export | Wasm type |
|---|---|---|---|---|
| `void TimerCallback()`, in `system` | `v` | `run_v` | `cobalt_runtime_run_v` | `[i32] -> []` |
| `void ErrorCallback(Handle player, Error error, string message)`, in `player` | `vi` | `run_vi` | `cobalt_runtime_run_vi` | `[i32 i32] -> []` |
| `void StatusCallback(Handle player, State state)`, in `player` | `vii` | `run_vii` | `cobalt_runtime_run_vii` | `[i32 i32 i32] -> []` |
| `bool ReadyCallback()`, in `app` | `i` | `run_i` | `cobalt_runtime_run_i` | `[i32] -> [i32]` |
| a callback type with the parameters `(int64_t position, double volume)` and no result | `vjd` | `run_vjd` | `cobalt_runtime_run_vjd` | `[i32 i64 f64] -> []` |

*Informative.* The first three rows are callback types of the source tree, and `runtime.widl` (4.7) declares their run functions. `ErrorCallback` and the five callback types of `drm.widl` all pass their parameters in the payload, so they share `run_vi`. `ReadyCallback` is of the example interface `app`, and `run_i` is declared by the `runtime` of 10.2, not by the one of the source tree, where no callback type has a result. The last row is declared nowhere: no callback type of the source tree has a 64-bit or a floating-point parameter. A `runtime` whose interfaces had one would declare `run_vjd`.

- **R13.7** To run a callback, the host calls the run function of its type's signature, with the callback's id and arguments.
- **R13.8** If the id is not in use, or is in use for a callback of another signature, the run function MUST do nothing: it does not call `take`, and it returns the zero value (R15.4). This is not a fault.

### 13.3 Parameters and results
- **R13.9** A function passes its parameters in one of two ways:

  | The function | Wasm parameters | Where its parameters are |
  |---|---|---|
  | has only scalar parameters, or none | one value for each parameter (R11.8), in the order of the IDL parameters | in the Wasm values |
  | has a parameter that is a `string`, an array, a struct or an optional type | one `i32`: the *payload size* in bytes | all in the *payload* (R13.11), the scalar ones too |

  A callback type that has only scalar parameters, and more than `MAX_CALLBACK_PARAMS` of them (R4.22), passes them the second way too. An export with only scalar parameters always passes them the first way.

  A payload is a block of bytes that the host writes into the guest's memory: into a buffer that the guest has given, or into memory that the guest gives with `take` during the call (13.4).
- **R13.10** The result follows R11.9.
- **R13.11** A payload is one block of bytes. Its length is the payload size. It has two parts: the *header* at the start, and the *data* after it.

  **The header** holds all of the function's parameters, one after another in the order declared. They are laid out exactly as the fields of a struct would be (R6.34), and the header's size is the size of that struct, trailing padding included. So it MUST be less than 2³² bytes, as the size of a struct (R6.48):

  | Parameter type | In the header |
  |---|---|
  | a scalar type | the value, as it is stored in memory (R11.4) |
  | `string`, `ARRAY(T)` | 8 bytes: a pair, which is an address and a count (11.3). The bytes or elements themselves are in the data part. |
  | `ARRAY(T, N)` | its `N` elements, in place |
  | a plain struct | the struct's bytes, in place. Nothing of it is in the data part. |
  | an indirect struct | the struct's bytes, in place. Each `string` or `ARRAY(T)` field inside it is an address and a count, with its bytes or elements in the data part. Every other field is in place. |
  | `OPTIONAL(T)` | 4 bytes: an address (11.5), which is 0 if there is no value. The `T` itself is in the data part, with the bytes and elements of its own strings and arrays. |

  **The data** holds the bytes of every string, the elements of every variable-length array, and the value of every optional value that is there, that the arguments contain. This includes those inside a struct, inside an array or inside another optional value.

  The host decides where each piece of data sits within the data part. The guest MUST NOT rely on any order. Bytes between pieces, which alignment can require, are padding (R6.35).

  Two pieces of data MAY share bytes.

  The address of a string or of an array in a payload is an address in the guest's memory (R11.1), as it is everywhere else: the address of its first byte or element. The host knows where it writes a payload (13.4), so it knows where each piece of data is. If the count is not 0, the bytes or elements MUST lie inside the payload, and the address MUST be a multiple of the element type's alignment. If the count is 0, the address MUST NOT be 0, and MUST be a multiple of that alignment too. It need not lie inside the payload: the guest reads nothing at it (R11.7).

  The address of an optional value in a payload is an address in the guest's memory too. If there is a value, it MUST lie inside the payload, and its address MUST be a multiple of the alignment of its type: it is not 0 (R11.10).

  So the guest uses a payload as the host wrote it, and where the host wrote it. It has nothing to change in it before it reads it. A copy of a payload at another address still refers to the data of the first one.

  *Informative.* A guest binding gives a string or an array of a payload to guest code as its language has it: in Rust a `&str` or a `&[T]`, which the binding makes from the two words of the pair (R17.31). Such a reference must not be null and must be aligned, also when it is empty. That is why the address of an empty string or array is not free in a payload. An optional value is an `Option<&T>` in Rust: one word, which is 0 for none.

  *Example.* `drm.widl` declares the callback type `void SessionUpdatedCallback(Handle drm_system, int32_t ticket, Status status, string error_message, ARRAY(uint8_t) session_id)`. Its header is laid out as a struct with these five fields would be, though no IDL file declares that struct. The generated host glue declares it, with a `guest::string_view` or a `guest::span` for the two words of a pair (11.3), and checks its size. From `cobalt/wasm/gen/host/drm_glue.cc`:
  ```cpp
  struct CobaltDrmSessionUpdatedCallbackHeader_ {
    CobaltRuntimeHandle drm_system;
    int32_t ticket;
    CobaltDrmStatus status;
    guest::string_view error_message;
    guest::span<const uint8_t> session_id;
  };
  static_assert(sizeof(CobaltDrmSessionUpdatedCallbackHeader_) == 28 &&
                alignof(CobaltDrmSessionUpdatedCallbackHeader_) == 4);
  ```
  The five parameters are at the offsets 0, 4, 8, 12 and 20, and the header is 28 bytes. The only Wasm parameter of the callback type is the payload size.

*Example 1.* A callback of the type `void ErrorCallback(Handle player, Error error, string message)`, which `player.widl` declares, is run with the message `decode failed`. Its Wasm parameters are the callback id and the payload size, 32. The host writes the payload at 0x20000 in the guest's memory. The header holds the three parameters:

| Part | Offset | Size | Content |
|---|---|---|---|
| header | 0 | 4 | `player` |
| header | 4 | 4 | `error` |
| header | 8 | 4 | `message`: address = 0x20010 |
| header | 12 | 4 | `message`: count = 13 |
| data | 16 | 13 | the bytes of `decode failed` |
| padding | 29 | 3 | unused |

The guest finds `player` at 0x20000, `error` at 0x20004 and the message's bytes at 0x20010, which is the address that the header has for them. At another address the payload would hold another address for the message. The 3 bytes after the message are unused: the support code of the host binding gives every piece of data a multiple of 8 bytes (`PayloadAlign`, in `cobalt/wasm/host/core/payload.h`). No rule asks for that: a host could also send 29 bytes.

*Example 2: an array of indirect structs, and padding.* A callback of the type `void SessionKeyStatusesChangedCallback(Handle drm_system, ARRAY(uint8_t) session_id, ARRAY(KeyInfo) keys)`, which `drm.widl` declares, is run with a session id of 6 bytes and with two keys, whose key ids have 16 bytes each. A `KeyInfo` is an indirect struct of 12 bytes: its `key_id`, which is a pair, and its `status`. The two `KeyInfo` are in the data part, in place, and the bytes of their key ids are elsewhere in the data part. The host puts the session id first, then the array of the two `KeyInfo`, and the key ids after the array. The payload is 88 bytes, and it is at 0x20000 again:

| Part | Offset | Size | Content |
|---|---|---|---|
| header | 0 | 4 | `drm_system` |
| header | 4 | 4 | `session_id`: address = 0x20018 |
| header | 8 | 4 | `session_id`: count = 6 |
| header | 12 | 4 | `keys`: address = 0x20020 |
| header | 16 | 4 | `keys`: count = 2 |
| padding | 20 | 4 | unused |
| data | 24 | 6 | the bytes of the session id |
| padding | 30 | 2 | unused |
| data | 32 | 4 | `keys[0].key_id`: address = 0x20038 |
| data | 36 | 4 | `keys[0].key_id`: count = 16 |
| data | 40 | 4 | `keys[0].status` |
| data | 44 | 4 | `keys[1].key_id`: address = 0x20048 |
| data | 48 | 4 | `keys[1].key_id`: count = 16 |
| data | 52 | 4 | `keys[1].status` |
| data | 56 | 16 | the bytes of the key id of `keys[0]` |
| data | 72 | 16 | the bytes of the key id of `keys[1]` |

A `KeyInfo` has an alignment of 4, so the array can't start at offset 30, where the session id ends: the 2 bytes after the session id are padding. The 4 bytes after the header are unused for another reason: the support code of the host binding starts every piece of data at a multiple of 8, as in Example 1. No rule asks for that. A host could also put the two `KeyInfo` first, at offset 20, the key ids after them, at 44 and 60, and the session id last, at 76. That payload has no padding and is 82 bytes. Both are valid, because the host decides the order.

*Example 3: an export.* The export `bool on_deep_link(string url)` of the example interface `app` (10.2) is called with the URL `https://example.com/watch?v=42`, which has 30 bytes. Its only Wasm parameter is the payload size, 40, and its Wasm result is the `bool`, as an `i32`. The header is the pair of `url`. With the payload at 0x20000:

| Part | Offset | Size | Content |
|---|---|---|---|
| header | 0 | 4 | `url`: address = 0x20008 |
| header | 4 | 4 | `url`: count = 30 |
| data | 8 | 30 | the bytes of the URL |
| padding | 38 | 2 | unused |

*Example 4: a callback type with many scalar parameters.* `MAX_CALLBACK_PARAMS` is 5 in `runtime.widl` (4.7). No callback type of the source tree has more scalar parameters than that, so the callback type of this example is declared nowhere: `void StatsCallback(uint32_t frames, uint32_t dropped, int64_t position, double rate, bool stalled, uint32_t bitrate)` has six parameters, all scalar. That is more than five, so they are passed in the payload (R13.9). The header is laid out as this struct would be, though no IDL file declares it:
```c
struct {
  uint32_t frames;
  uint32_t dropped;
  int64_t position;
  double rate;
  bool stalled;
  uint32_t bitrate;
};                     // a plain struct: 32 bytes
```
Its Wasm parameters are the callback id and the payload size, 32, so its signature is `vi`. The header is the struct, and there is no data:

| Part | Offset | Size | Content |
|---|---|---|---|
| header | 0 | 4 | `frames` |
| header | 4 | 4 | `dropped` |
| header | 8 | 8 | `position` |
| header | 16 | 8 | `rate` |
| header | 24 | 1 | `stalled`: one byte, 0 or 1 |
| padding | 25 | 3 | unused |
| header | 28 | 4 | `bitrate` |

### 13.4 `take`
- **R13.12** `take` is the import that the `runtime` interface declares (R4.24): `bool take(uint32_t dst, uint32_t size, uint32_t capacity)`. In the guest module it is the import `cobalt_runtime.take` (R12.1), with the Wasm type `[i32 i32 i32] -> [i32]`. `dst` is an address, and `size` and `capacity` are numbers of bytes. With `take` the guest gives the host memory for a payload: for the payload of the call in progress and, if `capacity` is not 0, for later ones too. The *buffer* of the guest is the `capacity` bytes at the `dst` of its last `take` whose `capacity` was not 0. Until the first such `take` the guest has no buffer, and the capacity of its buffer counts as 0.
- **R13.13** Where the host writes the payload of a call depends on the payload size, which the call passes (R13.9):
  - *The payload fits the buffer:* its size is not more than the capacity of the guest's buffer. The host writes the payload at the start of the buffer, before it calls the guest. The guest MUST NOT call `take` during that call.
  - *It does not fit.* The guest MUST call `take` once while it handles the call, with the payload size as `size`. `dst` MUST be a multiple of 8. `capacity` MUST be 0, or not less than `size`. The `size` bytes at `dst` MUST be valid (R11.3), and the `capacity` bytes too.

  So the guest knows from the payload size alone whether it has to call `take`, and both sides use the same rule.
- **R13.14** In `take` the host writes the payload at `dst`, and returns 1. If `capacity` is not 0, the memory at `dst` is the guest's buffer from then on, in place of the one before. If `capacity` is 0, the memory is for this payload only, and the guest's buffer is what it was. The host need not write the padding of a payload (R6.35), there or in the buffer: those bytes keep what the memory held.
- **R13.15** The guest MUST keep its buffer valid, and where it is, until a `take` has given the host another one: the host writes to the buffer whenever it makes a call whose payload fits. Outside a call from host to guest the guest MUST NOT rely on what the buffer holds. During a call that has a payload, the guest MAY change the bytes of the payload, wherever it is. There is at most one call from host to guest in progress (R7.15), so one buffer serves every call, and `take` acts on the call in progress.
- **R13.16** A call to `take` is a fault (chapter 15) if no payload waits for it, if `size` is not the size of that payload, if `capacity` is neither 0 nor at least `size`, or if the bytes at `dst` that R13.13 names do not lie inside the guest's memory. The host then writes nothing and returns 0. No payload waits if no call from host to guest is in progress, if that call has no payload, if the host wrote its payload to the buffer, or if the payload was taken already. A `dst` that is not a multiple of 8 is no fault: the host only writes bytes there, and checks the alignment as R12.9 says, with a `DCHECK`.

  A payload waits only during its call. If the guest returns from a call without the `take` that R13.13 asks for, the host drops the payload when the call returns, and a `take` later is a fault, as any `take` for which no payload waits (15.3).

*Example.* The guest binding of 17.2 starts with no buffer. A callback is run with a payload of 32 bytes, as in Example 1 of 13.3. The capacity counts as 0, so the payload does not fit: the guest allocates 8,192 bytes at 0x20000 and calls `take(0x20000, 32, 8192)`. The host writes the 32 bytes at 0x20000, keeps the buffer, and returns 1. The next callback has a payload of 96 bytes, which fits: the host writes it at 0x20000 and then runs the callback, and the guest calls no `take`. A later payload of 20,000 bytes does not fit: the guest allocates 32,768 bytes at 0x30000, calls `take(0x30000, 20000, 32768)`, and frees the 8,192 bytes at 0x20000 when `take` has returned.

## 14. The guest module
- **R14.1** A guest is one WebAssembly module. It MUST define exactly one linear memory, with 32-bit addresses and not shared, and MUST export it under the name `memory`. The memory can grow whenever guest code runs. It MUST stay smaller than 2 GiB: at most 32,767 pages. So every address in it, and the size of everything in it, fits a signed 32-bit integer: host code gives such a size to the platform as an `int`. The host makes the instantiation fail if the memory is shared, or larger than that (R14.6). It does not check that the memory has 32-bit addresses. Of a memory that grows to 2 GiB or more later, the host uses only the part below 2 GiB: an address or a size that reaches past it is a fault, as one that is not inside the memory (R12.9).
- **R14.2** Import namespaces that start with `cobalt_` are reserved for this specification. Each import of the guest module in such a namespace MUST be an import declared in the IDL files (R12.1), with exactly the Wasm type that Part III gives it.
- **R14.3** A guest module need not import every declared import.
- **R14.4** A guest module MUST export every export declared in the IDL files (R7.12, R13.1), with exactly the Wasm type that Part III gives it. This includes the run functions of `runtime` (R13.6).
- **R14.5** Export names that start with `cobalt_` are reserved for this specification. A guest module MUST NOT export such a name, other than those of R14.4.
- **R14.6** The host looks up the guest module's memory and its exports when it instantiates it. Instantiation MUST fail if the memory or a declared export is missing. The host SHOULD also make instantiation fail if the guest module breaks R14.1, R14.2 or R14.4 in another way, such as an import or an export with another Wasm type. The host need not detect a guest module that breaks R14.5.
- **R14.7** A guest module MUST NOT call an import of a `cobalt_` namespace while it is instantiated, which the start function of a module could do. The guest and the page ensure this. The host does not check it, and what such a call does is not defined.

## 15. Faults and dead instances

### 15.1 Faults
A *fault* is a guest bug that the host detects. There are five:

| Where | The bug |
|---|---|
| a call to an import | an address whose bytes do not lie inside the guest's memory (R12.9) |
| a call to `take` | one of the cases of R13.16 |
| a call to an import | the instance has 65,536 resources, and the import adds one more (R16.45) |
| a call to an import | the import removes a resource that another resource depends on (R16.47) |
| a call from host to guest (an export or a callback) | the guest traps, for example because Rust code panics |

Host code can also report a guest bug that it finds in its own function, with `Fault()` of `WasmEnv` and a message that says what the guest did. The instance then ends as it does for one of the five.

- **R15.1** A fault is unrecoverable. The host logs an error with a message that says what the guest did. A fault is a bug in the guest, and not a fatal error of the host: in every build the host keeps running, and shuts the instance down. The instance is *dead* from the moment of the fault, and it stays dead. R15.7 defines how the host shuts an instance down. In the host binding, `Fault()` of `WasmEnv` reports a fault, with the message: it does the first step of R15.7 (E4.5 of the engine binding document). The env keeps the message of the fault that ended the instance, and `fault_message()` of `WasmEnv` returns it: the string is empty if no fault has ended the instance. After a fault the env calls its `OnFault()`, in a task: an engine layer overrides it to tell script of the fault. Part IV of the engine binding document describes the lifetime and the ownership of an instance in Cobalt.
- **R15.2** The call that causes a fault is itself handled as a call on a dead instance (R15.5), if the host binding finds the fault before it calls the host's function: the address of an argument (R12.9), or one of the cases of `take`. A fault inside the host's function comes after that: an address that is stored in memory, when host code reads what it refers to (R12.9), `AddResource()` on an instance that has 65,536 resources (R16.45), `RemoveResource()` of a resource that another one depends on (R16.47), or a call of `Fault()`. The instance is dead from the moment of the fault (R15.1), but R15.5 can't hold for the call that is running: the host's function was called, it runs to its end, and the import returns what the function returns. What the function wrote to the guest's memory stays there. From the fault on, every string and every array that the function reads in the guest's memory through a `guest::` type is empty (R16.36).
- **R15.3** If the instance dies during a call from host to guest, because the guest traps or because a call it makes is a fault, the host code that made the call receives the zero value, whatever the guest returns.
- **R15.4** The *zero value* is 0 for an integer type, 0.0 for a float type, false for `bool`, and the value 0 for an enum. A function whose result is `void` just returns. For an enum this is the one exception to R6.10: the value 0 is sent whether or not the enum declares it.

### 15.2 Dead instances
An instance is *dead* once the host has shut it down, after a fault or for any other reason.
- **R15.5** On a dead instance, every import, `take` included, does nothing: the host's function is not called, and nothing is written to the guest's memory. If the call returns, it returns the zero value.
- **R15.6** The host MUST NOT call an export or run a callback of a dead instance. Host code that tries to gets the zero value.
- **R15.7** An instance ends when a fault is reported, or when its env is destroyed. The host ends it in two steps:
  1. *At once.* The instance is dead: every `WasmEnvPtr` to it is null (R16.6).
  2. *Later.* The host tells every resource of the instance that the instance has ended, and then destroys the resources (R16.48). It does this once, on the instance's thread, in a task of its own. The first step can happen inside an import, or inside a call from host to guest, and this step does not run there. If the env is destroyed first, with or without the first step before it, the env does this step when it is destroyed.

  Between the two steps the resources still exist, and the instance is dead: a callback that a resource runs does nothing (R16.21).

### 15.3 Guest bugs that are not faults *(informative)*
The host does not detect these, and they do not end the instance:
- a callback id that is 0, or that the guest never registered (R13.2, R6.47): running it later does nothing (R13.8);
- an enum value that the enum does not declare: in a build with `DCHECK`s on, the `DCHECK` of R12.10 fails, and in another build it is undefined behaviour of the host;
- an address that is not a multiple of the alignment of its type (R11.3), or a `dst` of `take` that is not a multiple of 8 (R13.13): in a build with `DCHECK`s on, the `DCHECK` of R12.9 fails, and in another build it is undefined behaviour of the host, unless the type is aligned to 1;
- a call with a payload that does not fit the guest's buffer, during which the guest calls no `take` (R13.13): the guest then reads memory that holds no payload. If the guest calls `take` after that call has returned, that is a fault (R13.16): the host keeps what it needs to write the payload only until the call returns, and no payload waits then;
- a `bool` other than 0 and 1;
- a `string` that is not valid UTF-8;
- `*` arguments that overlap other arguments.

A host function receives these values as they were sent, which can lead to unexpected results. For a `bool` byte in memory that is not 0 or 1, the receiver's behaviour is undefined (R6.4).

A result of 0 can reach a caller after a fault, on a dead instance, or when the host runs a callback that the guest has dropped.

A guest module can also have an import or an export whose Wasm type is not the one that Part III gives it (R14.2, R14.4). The host and the guest are built from the same IDL files (R9.1), so this is a mistake in the build. A host that does not check the Wasm types when it instantiates the module (R14.6) then passes and receives wrong values in the calls of that function. If it notices the difference during a call, it can shut the instance down (15.2).

---

# Part IV. The C++ host binding

Part IV defines the C++ code that the IDL generator writes for the host, and what host code has to provide. The names, signatures and type mappings in it are normative. Function bodies in the examples of host code only illustrate. Section 16.9 defines what the generated glue does.

## 16. The C++ host binding

### 16.1 Generated files
- **R16.1** For each interface that has declarations (R4.9), the IDL generator writes three files, named after the interface. A file has nothing but its first comment if the interface has nothing for it: an interface with only constants and types has such a `_raw.h` and such a `_glue.cc`. `runtime` is the exception: it has no glue file (R16.8). The first comment of a file says which IDL file it is generated from, and what the file is. It can end with a paragraph that tells how the file is made again, such as "To change this file, change the IDL file and run cobalt/wasm/tools/regen.py.", and a file can have a licence comment before it.

| File | Content | Used by |
|---|---|---|
| `<interface>_host.h` | the interface's constants, types and callback types (16.3, 16.6), with the `guest::` struct of each indirect struct (R16.31); a declaration of the function of each import, which host code implements (16.4); a declaration of the function of each export, which host code calls (16.7) | host code, the glue |
| `<interface>_raw.h` | a declaration of the raw function of each import and export (16.8) | the glue, the engine binding |
| `<interface>_glue.cc` | the glue (16.9): the definition of the raw function of each import and of the function of each export, and what these need: the function that a callback runs, and the functions that work out the size of a payload and write it (R16.37, R16.41) | nothing includes it: it is compiled into the host |

  `<interface>_host.h` is the file that people read, so the comments of the IDL file are carried into it, with their text unchanged. The comment above `interface` goes into the first comment of the file. The comment of a constant, a type, an enumerator, a field, an import or an export goes with what is generated for it: above it, or after it on the same line, as in the IDL file. Above the code for an import, an export or a callback type, `<interface>_host.h` and `<interface>_glue.cc` also have the declaration itself as a comment. `<interface>_raw.h` has none of these comments. G6.6 and G6.7 of the generators document have the details.

  An example of generated C++ code in this document is a part of a generated file, as the IDL generator writes it, with its comments and its line breaks. The file is one of the source tree, in `cobalt/wasm/gen/host/`, or one of `app` (10.2), which is not in the source tree. An example leaves out the licence comment and the first comment of a file, and a line `// ...` stands for lines that it leaves out. The examples of host code are written for this document.

*Informative.* An import and an export each use all three files, in opposite directions:

| | `<interface>_host.h` declares | `<interface>_raw.h` declares | `<interface>_glue.cc` defines |
|---|---|---|---|
| an import | the function that host code implements | its raw function, which the engine's import binding calls | the raw function: it checks the arguments and calls the host's function |
| an export | the function that host code calls | its raw function, which the engine's export binding defines | the export's function: it builds the payload and calls the raw function |
| a callback type | the callback type's alias | nothing: a callback runs through a run function of `runtime` (R13.7) | the function that a callback of the type runs |
| an indirect struct | the struct that host code fills, and its `guest::` struct, which host code of an import reads in the guest's memory (R16.9) | nothing | for a struct that an export or a callback passes (R16.41), `DataSize` and `WriteStruct`: what the struct takes in a payload, and how the struct that host code fills is written there as the `guest::` struct |

- **R16.2** The IDL generator also writes the *binding description*, the file `binding_description.json`: a list of every import and export, with its Wasm name (R12.1, R13.1), its Wasm types, and the name of its raw function (16.8). It is the same for every engine. Each engine has an *engine generator*, which reads the description and writes the *engine binding* of that engine, in full: the *import binding*, which calls the raw function of each import (R16.29), and the *export binding*, which defines the raw function of each export (R16.30). The engine binding document defines the binding description and the engine binding.
- **R16.3** Every generated name follows 5.5. Everything generated is in the C++ namespace `cobalt::wasm`, and the raw functions are in `cobalt::wasm::raw`. The types of data as it is stored in the guest's memory are in `cobalt::wasm::guest` (R16.10, R16.31).
- **R16.4** Host code includes the `_host.h` files only. It never uses a raw function.

### 16.2 Support code
The generated code builds on a small amount of hand-written code, which is the same for every interface and for every engine. It is in `cobalt/wasm/host/core/`.

| File | What it is for |
|---|---|
| `wasm_env.h`, `wasm_env.cc` | `WasmEnv`, one instance of a guest module, and `WasmEnvPtr`, a weak pointer to it. For the glue, the env also has what a call needs: the checked views of data in the guest's memory, `GuestValue()`, `GuestArray()` and `GuestString()` (R12.9), and `is_dead()`, which says whether a check has failed (R16.34), `BeginImport()`, `EndImport()`, `BeginExport()` and `EndExport()`, with which a build that has DCHECKs enabled checks when a call is made (R16.34, R16.37), and, for the payload of a call to the guest, `payload_capacity()`, `StartPayloadWrite()`, `KeepPayloadForTake()`, `ClearPayload()` and `TakePayload()` (R16.37, 13.4). For the engine binding, it has `ForImport()`, which gives the env of the current thread when an import starts (E5.2 of the engine binding document). `Current()` gives that env to the types of `guest.h`. |
| `payload.h` | `PayloadWriter`, which writes a payload into the guest's memory and gives the address of each piece of it, and `PayloadAlign()`, which says what a piece of data takes in one (R16.38) |
| `guest.h` | `guest::string_view` and `guest::span<const T>`: a string and a variable-length array, as they are stored in the guest's memory and in a payload (11.3). And `guest::optional<const T>`: an optional value as it is stored there, which is one address (11.5). Host code reads through them in place (R16.10, R16.36), and the glue of an export sets them (R16.38). |
| `wasm_resource.h`, `wasm_resource.cc` | `WasmResource`: what host code keeps for an instance, and the guest names by a handle (16.10) |
| `runtime_take.cc` | the raw function of `take` (R16.8) |

Host code uses these names of the support code:

| Name | What it is |
|---|---|
| `WasmEnv` | one instance of a guest module, with its memory. `GetWeakPtr()` gives its `WasmEnvPtr`. `task_runner()` gives the task runner of the instance's thread, and `IsOnInstanceThread()` says whether the caller is on that thread. `Fault()` reports a fault (chapter 15), on the instance's thread, with a message that says what the guest did: host code calls it for a bug of the guest that it finds itself (R16.46). `fault_message()` gives the message of the fault that ended the instance (R15.1). `AddResource()`, `GetResource()`, `RemoveResource()` and `AddResourceDependency()` are for the resources of the instance (16.10). |
| `WasmEnvPtr` | a weak pointer to a `WasmEnv`: `base::WeakPtr<WasmEnv>` |
| `guest::string_view`, `guest::span<const T>` | a string and a variable-length array in the guest's memory, inside what an import receives (R16.10). `get()` gives the data (R16.36). |
| `guest::optional<const T>` | an optional value in the guest's memory, inside what an import receives (R16.10). `get()` gives a pointer to the value, or null (R16.36). |
| `WasmResource`, `WasmResourceType` | the base class of a resource, and the enum of the classes of resources (16.10) |

- **R16.5** Every function of 16.4 and 16.7 has `const WasmEnvPtr& env` as its first parameter. It says which instance the call belongs to. A raw function has `WasmEnv& env` instead (R16.27).
- **R16.6** A `WasmEnvPtr` is null once its instance is dead (chapter 15) or gone, and it stays null. Host code that needs the instance later keeps a copy of `env`. It MUST NOT keep a `WasmEnv*` or a `WasmEnv&`.
- **R16.7** A `WasmEnvPtr` MAY be copied, kept and destroyed on any thread. It MUST be dereferenced only on the instance's thread. Passing it to an export's function (16.7) counts as dereferencing it.
- **R16.8** `take` and the run functions are internal to the binding. For `runtime` the IDL generator writes raw functions only (16.8): `runtime_host.h` has the interface's constants and types, with no function of 16.4 or 16.7, and there is no `runtime_glue.cc`. The support code defines the raw function of `take`, and the engine's export binding defines the raw functions of the run functions (R16.2). Host code does not implement `take` and does not call a run function: it runs a callback by calling `Run` on it (16.6). An enum, a struct or a callback type that `runtime` declares (R4.26) is in `runtime_host.h`, as for any interface. No glue is generated for them in `runtime`: the glue file of each interface that uses the type has what it needs for it (R16.32).

### 16.3 Types
- **R16.9** Each declaration of an interface becomes this in `<interface>_host.h`:

| IDL declaration | C++ |
|---|---|
| constant | `inline constexpr` of the matching type; `std::string_view` for a `string` constant. A constant whose type is written as a typedef has the type that the typedef names, not the alias (R6.19). |
| enum | an ordinary enum with `uint32_t` as its underlying type. Its enumerators have the names of 5.5. After it, `<interface>_host.h` defines `inline constexpr bool IsValid(E value)`, true for the values that the enum declares. |
| typedef of a number type, `bool` or `ARRAY(T, N)`, or of another such typedef | a type alias (`using`) |
| typedef of `ARRAY(T)`, or of another such typedef | no type of its own: wherever it is used, the generated code writes the type it names |
| plain struct | a struct with the same fields in the same order. If it holds an enum at any depth, also in a fixed-size array, `<interface>_host.h` also defines `inline constexpr bool IsValid(const S& value)` after the struct's layout checks (R16.11), true if all of its enums are declared. |
| indirect struct | two structs with the same name, in two namespaces. The first, in `cobalt::wasm`, is the struct that host code fills: it has the same fields, and its strings and arrays are views of the host's data. Host code fills it for an export or a callback, and the glue writes it in the payload (R16.41). The second is its `guest::` struct (R16.31): the struct as it is stored in the guest's memory, which host code of an import reads in place. Both are declared for every indirect struct, whether an import receives it or an export or a callback sends it. So host code of an import that wants the data of a `guest::` struct in a struct of the host fills the first one itself, with what it reads (R16.36): the binding has no function that does it, since that takes a place for each array of indirect elements, and reads all of the struct. |
| callback type | an alias of `base::RepeatingCallback` (16.6) |

  The comment above the `IsValid` of an enum is `// True for the values that the enum declares.`. Its body is a `switch` over the enumerators, with no `default:`, in which every enumerator returns true, and then `return false;`. The comment above the `IsValid` of a plain struct is `// True if all of its enums are declared.`. Its body checks each field that is an enum or holds one, in order:
  - If none of these fields is a fixed-size array, it is one statement: `return IsValid(value.a) && IsValid(value.b);`.
  - Otherwise it has one statement for each of these fields, and then `return true;`. For an enum or a plain struct, the statement is `if (!IsValid(value.f)) { return false; }`. For a fixed-size array, it is that statement for an element, inside one loop for each depth of arrays: `for (const auto& e0_ : value.f) { … }`, with `e1_` for the next depth, and so on.

- **R16.10** Inside a struct or an array, each type is written like this. The middle column is for the data of the host: a struct that host code fills (R16.9), and an array that an export or a callback sends. The last column is for data as it is stored in the guest's memory: a `guest::` struct (R16.31), and an array that an import receives.

| IDL type | C++ type of a field or element, in data of the host | In the guest's memory |
|---|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, `double`, `uint8_t`, `bool` | the same type | the same type |
| enum, plain struct, typedef | its generated type (R16.9) | the same type |
| indirect struct `S` | `S` | `guest::S` |
| `ARRAY(T, N)` | `std::array<T, N>` | the same type |
| `string` | `std::string_view` | `guest::string_view` |
| `ARRAY(T)` | `base::span<const T>` | `guest::span<const T>`, with `T` as this column has it |
| `OPTIONAL(T)` | `std::optional<T>`, with `T` as this column has it | `guest::optional<const T>`, with `T` as this column has it |

  `guest::string_view` and `guest::span<const T>` are types of the support code (`guest.h`, 16.2). Each is the pair of 11.3, an address and a count: 8 bytes, aligned to 4. `guest::optional<const T>` is a type of the support code too: the address of 11.5, 4 bytes, aligned to 4. An `OPTIONAL(S)` of an indirect struct `S` is a `std::optional<S>` in the struct that host code fills, and a `guest::optional<const guest::S>` in the guest's memory. So an `ARRAY(ARRAY(string))` is a `guest::span<const guest::span<const guest::string_view>>` in the guest's memory. The `const` says that host code does not write through it, as in `base::span<const T>`. R16.36 says how host code reads through them. Inside the namespace `guest`, the generated code writes these types, and `guest::S`, with the prefix too: a field can have the name of one of them, `span` for example, and would hide it for the fields after it.

- **R16.11** A generated plain struct has exactly the layout of Part III. The header checks this at compile time: the size and alignment of the struct, and the offset of every field. So that this holds on every target, a member whose type is `int64_t`, `uint64_t` or `double`, a typedef of one of them, or a fixed-size array of them, is declared with `alignas(8)`: `alignas(8) int64_t latency;`. Part III aligns these types to 8 (6.12), and a C++ compiler for 32-bit x86 aligns them to 4 inside a struct. `alignas(8)` is not a part of the member's type, which is that of R16.10. A member whose type is a struct needs none: the struct has its alignment from its own members. The `guest::` struct of an indirect struct has the layout of Part III too, and the same checks (R16.31). The struct that host code fills for an indirect struct (R16.9) does not have that layout, and has no `alignas`.
- **R16.12** An enum value that host code receives from the guest is a declared one if the guest keeps R6.10. The host binding checks this only with the `DCHECK` of R12.10, for the arguments of an import. Host code converts a received value with `static_cast` to a type whose values include the enum's values, such as the Starboard enum of the same name. A value in a `*` value, a value in a `guest::` struct or in an array whose elements are not plain (R16.35), and the result of an export or a callback are not checked, and the zero value of R15.4 can be undeclared: host code checks such a value with `IsValid` before it relies on it.

*Example.* A plain struct with a 64-bit member, which has `alignas(8)`, and its layout checks (R16.11), from `cobalt/wasm/gen/host/media_host.h`:
```cpp
// The audio configuration of one audio output.
struct CobaltMediaAudioConfiguration {
  // UNKNOWN if the device can't tell.
  CobaltMediaAudioConnector connector;
  // The latency of audio over this output that is to be expected, in
  // microseconds. 0 if the device can't tell.
  alignas(8) int64_t latency;
  // The audio coding that this connection uses.
  CobaltMediaAudioCodingType coding_type;
  // How many audio channels this output supports now. 0 if the device can't
  // tell: the caller can then assume stereo.
  int32_t number_of_channels;
};
static_assert(sizeof(CobaltMediaAudioConfiguration) == 24 &&
              alignof(CobaltMediaAudioConfiguration) == 8);
static_assert(offsetof(CobaltMediaAudioConfiguration, connector) == 0);
static_assert(offsetof(CobaltMediaAudioConfiguration, latency) == 8);
static_assert(offsetof(CobaltMediaAudioConfiguration, coding_type) == 16);
static_assert(offsetof(CobaltMediaAudioConfiguration, number_of_channels) ==
              20);
```
An indirect struct, from `cobalt/wasm/gen/host/drm_host.h`. Only imports receive `SampleInfo`, in a sample of `player`. It has its two structs all the same: the struct that host code fills, with the comments of the IDL file, and then its `guest::` struct, in the namespace `guest`, with its layout checks (R16.31). `KeyId` is a typedef of `ARRAY(uint8_t)` in `drm.widl`, which has no type of its own: the field `key_id` is written with the type that it names:
```cpp
// What the player needs to know to decrypt one sample.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  // At most INITIALIZATION_VECTOR_MAX_SIZE bytes, and not empty. A shorter
  // one, as of 8 bytes, is filled with zeros to that size.
  base::span<const uint8_t> initialization_vector;
  // The key that decrypts the sample. It is not empty.
  base::span<const uint8_t> key_id;
  // The subsamples of the sample: at least one. Together they are all the
  // bytes of the sample.
  base::span<const CobaltDrmSubSampleMapping> subsample_mapping;
};

namespace guest {

// `CobaltDrmSampleInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmSampleInfo {
  CobaltDrmEncryptionScheme encryption_scheme;
  CobaltDrmEncryptionPattern encryption_pattern;
  guest::span<const uint8_t> initialization_vector;
  guest::span<const uint8_t> key_id;
  guest::span<const CobaltDrmSubSampleMapping> subsample_mapping;
};
static_assert(sizeof(CobaltDrmSampleInfo) == 36 &&
              alignof(CobaltDrmSampleInfo) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_scheme) == 0);
static_assert(offsetof(CobaltDrmSampleInfo, encryption_pattern) == 4);
static_assert(offsetof(CobaltDrmSampleInfo, initialization_vector) == 12);
static_assert(offsetof(CobaltDrmSampleInfo, key_id) == 20);
static_assert(offsetof(CobaltDrmSampleInfo, subsample_mapping) == 28);

}  // namespace guest
```
An indirect struct that the host sends, from the same header: a callback type passes an array of `KeyInfo`. It has the same two structs:
```cpp
// A key of a session, and its status.
struct CobaltDrmKeyInfo {
  base::span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};

namespace guest {

// `CobaltDrmKeyInfo` as it is in the guest's memory and in a payload.
struct CobaltDrmKeyInfo {
  guest::span<const uint8_t> key_id;
  CobaltDrmKeyStatus status;
};
static_assert(sizeof(CobaltDrmKeyInfo) == 12 && alignof(CobaltDrmKeyInfo) == 4);
static_assert(offsetof(CobaltDrmKeyInfo, key_id) == 0);
static_assert(offsetof(CobaltDrmKeyInfo, status) == 8);

}  // namespace guest
```
The headers of the same directory have the other kinds. `system_host.h` has `using CobaltSystemTimestamp = int64_t;` for the typedef `Timestamp` of `system` (10.1). `runtime_host.h` has `using CobaltRuntimeHandle = uint32_t;` and `inline constexpr uint32_t COBALT_RUNTIME_INVALID_HANDLE = 0;`: `runtime.widl` (4.7) declares the constant as a `Handle`, and it is a `uint32_t` (R6.19). `drm_host.h` has the enum `CobaltDrmEncryptionScheme`, followed by its `IsValid`. `media_host.h` has an `IsValid` for the plain struct `CobaltMediaColorMetadata`, whose fields `primaries`, `transfer`, `matrix` and `range` are enums. `CobaltMediaColorMetadata` also has a fixed-size array, `std::array<float, 12> custom_primary_matrix;`. In `player_host.h`, the member `timestamp` of `guest::CobaltPlayerAudioSample` has `alignas(8)` (R16.11), and its member `drm_info` is an `optional<const CobaltDrmSampleInfo>`: the address of a `guest::` struct of `drm_host.h`, or 0. In the `CobaltPlayerAudioSample` that host code fills, `drm_info` is a `std::optional<CobaltDrmSampleInfo>`. In `media_host.h`, the member `color_metadata` of `guest::CobaltMediaVideoStreamInfo` is a `CobaltMediaColorMetadata`: a plain struct is the same type in both columns of R16.10.

### 16.4 Imports: the functions the host implements
- **R16.13** For each import of an interface other than `runtime`, `<interface>_host.h` declares a function with the import's generated name. Its parameters are `const WasmEnvPtr& env`, then one for each IDL parameter, with the same name and this type:

| IDL parameter | C++ parameter |
|---|---|
| a number type | the same type |
| `bool` | `bool` |
| an enum, or a typedef of a scalar type | its generated type |
| `string` | `std::string_view` |
| `ARRAY(T)`, `T` plain | `base::span<const T>` |
| `ARRAY(T)`, `T` not plain | `base::span<const G>`, where `G` is the type of an element in the guest's memory (R16.10): `guest::string_view`, `guest::span<const U>` or `guest::S` |
| `ARRAY(T, N)` | `const std::array<T, N>&` |
| a plain struct `S` | `const S&` |
| an indirect struct `S` | `const guest::S&` |
| `OPTIONAL(T)`, `T` a plain struct or a fixed-size array | `const T*`, which is null if there is no value: `const std::array<U, N>*` for an `ARRAY(U, N)` |
| `OPTIONAL(S)`, `S` an indirect struct | `const guest::S*`, which is null if there is no value |
| a callback type `C` | `C`, by value |
| `T*`, a value (R6.38) | `T*` |
| `ARRAY(T)*`, a buffer (R6.39) | `base::span<T>` |

  A typedef is written as its generated alias, where it has one (R16.9): a parameter of the type `Handle` is a `CobaltRuntimeHandle`. The result is `void`, or the C++ type of the IDL result.
- **R16.14** The host MUST define each of these functions exactly once.
- **R16.15** The glue calls the function on the instance's thread, with arguments that it has checked (R12.9). `env` is not null when the call starts, so host code uses it without a check, as in `env->task_runner()`. If the host's function shuts the instance down itself, `env` is null from then on. The host's function MUST NOT destroy the env of the instance, or what owns it, before it returns: `env` refers to a member of that env, and the glue can use the env after the function has returned.
- **R16.16** A `std::string_view`, span or reference argument, and the pointer of an optional argument, is valid until the host function returns: the guest's memory does not change while an import runs (R7.15). Host code MUST NOT use it after that, and copies what it needs to keep (R7.13). It refers to the guest's memory: the glue copies nothing (R16.35). The same holds for a `guest::` value inside such an argument, and for what its `get()` gives (R16.36): host code MUST NOT keep either, and MUST NOT call `get()` after the host function has returned. A callback is different: it is passed by value, and host code MAY store it and run it later (R16.22).

*Example.* Two of the imports of `system` (10.1), from `cobalt/wasm/gen/host/system_host.h`. The first has the comment of the IDL file, and both have the declaration as a comment (R16.1). `Timestamp* time` is a value (R6.38), and `Handle` is the typedef of `runtime.widl`:
```cpp
// Gives the time on a clock that never goes back and does not jump when the
// clock of the device is set. Its zero is not defined: use it to measure how
// long something takes.
// MODULE_IMPORT void monotonic_time(Timestamp* time);
void cobalt_system_monotonic_time(const WasmEnvPtr& env,
                                  CobaltSystemTimestamp* time);

// ...
// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
CobaltRuntimeHandle cobalt_system_set_timer(const WasmEnvPtr& env,
                                            uint32_t delay_ms,
                                            bool repeat,
                                            CobaltSystemTimerCallback callback);
```
An import with an array of indirect structs and a buffer, from `cobalt/wasm/gen/host/buffer_store_host.h`:
```cpp
// ...
// MODULE_IMPORT uint32_t add_buffers(Handle buffer_store,
//                                    ARRAY(Buffer) buffers,
//                                    ARRAY(BufferId)* ids);
uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids);
```
The host code of `system` is in `cobalt/wasm/host/system/system_host.cc`, which defines its four functions (R16.14). `cobalt_media_can_change_type` in `media_host.h` has two strings. `cobalt_player_get_preferred_output_mode` in `player_host.h` has two indirect structs, and an enum as its result.

### 16.5 Modifier `*` on parameters
A parameter with `*` is either a value or a buffer (R6.37). In both cases the host works directly on the guest's memory.
- **R16.17** A `T*` argument points to the guest's value, in the guest's memory. The host reads and changes it in place (R6.38). The pointer is valid only during the call.
- **R16.18** An `ARRAY(T)*` argument is a `base::span<T>`: the guest's buffer, in place. The host reads and changes its elements (R6.39). The span is valid only during the call.

*Example.* `monotonic_time(Timestamp* time)` of `system` has a value (16.4). `get_metrics(Handle drm_system, ARRAY(uint8_t)* metrics)` of `drm` has a buffer: `cobalt/wasm/gen/host/drm_host.h` declares its function. Host code that implements the two writes into the guest's memory through `time` and `metrics`. `MetricsOf()` stands for code of the host:
```cpp
void cobalt_system_monotonic_time(const WasmEnvPtr& env,
                                  CobaltSystemTimestamp* time) {
  *time = base::TimeTicks::Now().since_origin().InMicroseconds();
}

int32_t cobalt_drm_get_metrics(const WasmEnvPtr& env,
                               CobaltRuntimeHandle drm_system,
                               base::span<uint8_t> metrics) {
  const std::string text = MetricsOf(drm_system);
  if (text.size() <= metrics.size()) {
    metrics.copy_prefix_from(base::as_byte_span(text));
  }
  return static_cast<int32_t>(text.size());  // the size of the metrics
}
```

### 16.6 Callbacks
- **R16.19** For each callback type, `<interface>_host.h` declares a type alias with the type's generated name. It names a `base::RepeatingCallback` whose parameters are those of the callback type, with the types of the table in 16.7, and whose result is the callback type's result. A callback that the glue passes to an import stands for one callback of one instance.
- **R16.20** Host code runs a callback with `Run`. `Run` runs the guest's callback (13.2) and returns what the guest returned. A string that host code passes to `Run` MUST be valid UTF-8, and the data of the arguments MUST stay valid and unchanged until `Run` returns, as for an export (R16.25).
- **R16.21** `Run` does nothing, and returns the zero value (R15.4), if the instance is dead or gone, or if the guest has dropped the callback.

  *Informative.* The last case holds as long as the guest has not given the id of the dropped callback to a later callback. The Rust binding does that only after tens of thousands of other callbacks (R17.39).
- **R16.22** A callback can be copied, and kept for as long as host code wants, also after its instance is gone. It gives no access to the callback's id. The glue never passes a null callback. A callback that host code default-constructs is null, like any `base::RepeatingCallback`, and MUST NOT be run.
- **R16.23** `Run` MUST be called on the instance's thread. It MUST NOT be called while an import of the same instance is running, or while another call from host to guest of that instance is in progress (R7.15). In a build that has DCHECKs enabled, the support code treats a `Run` that breaks this as a fatal error of the host. Another build does not check it. A callback MAY be copied, moved and destroyed on any thread. Host code on another thread posts a task to the instance's thread, with the task runner of 16.2, which runs the callback.

*Informative: a warning.* A task that runs a callback later has to own the data of its arguments. `base::BindOnce` stores each argument with the type it is given. A `std::string` or a `std::vector` is copied into the task. A `std::string_view` or a span is stored as a view, and can point at freed memory when the task runs. Nothing detects this. It matters most for the views that an import receives, which are valid only during the call (R16.16). The example below binds a `std::string`.

*Informative.* A callback with a result can't be posted this way: a task has no result, so `base::BindOnce` of such a callback is not a task. Host code that needs the result calls `Run` on the instance's thread.

*Example.* `system.widl` (10.1) declares the callback type `TimerCallback`, and the import `set_timer` takes it (16.4). What `cobalt/wasm/gen/host/system_host.h` has for the callback type:
```cpp
// What a timer runs. It has no parameters and no result: whatever it needs
// is in the guest's closure.
// typedef void TimerCallback();
using CobaltSystemTimerCallback = base::RepeatingCallback<void()>;
```
`CobaltPlayerErrorCallback` in `player_host.h` is a callback type with parameters, `base::RepeatingCallback<void(CobaltRuntimeHandle player, CobaltPlayerError error, std::string_view message)>`: the import `create` of `player` takes it. `CobaltAppReadyCallback` in the `app_host.h` of `app` (10.2) has a result: it is a `base::RepeatingCallback<bool()>`.

Host code that runs the error callback of a player when another thread reports an error. `task_runner_` is `env->task_runner()`, and `error_callback_` is the callback: host code has kept both since the import `create`:
```cpp
// The media pipeline calls this on any thread. The task owns a copy of
// `message`, and runs the callback on the instance's thread.
void PlayerErrors::OnPipelineError(const std::string& message) {
  task_runner_->PostTask(
      FROM_HERE, base::BindOnce(error_callback_, player_,
                                COBALT_PLAYER_ERROR_DECODE, message));
}
```

### 16.7 Exports: the functions the host calls
- **R16.24** For each export of an interface other than `runtime`, `<interface>_host.h` declares a function with the export's generated name. Its parameters are `const WasmEnvPtr& env`, then one for each IDL parameter, with the same name and this type:

| IDL parameter | C++ parameter |
|---|---|
| a number type | the same type |
| `bool` | `bool` |
| an enum, or a typedef of a scalar type | its generated type |
| `string` | `std::string_view` |
| `ARRAY(T)` | `base::span<const T>` |
| `ARRAY(T, N)` | `const std::array<T, N>&` |
| a struct `S`, plain or indirect | `const S&` |
| `OPTIONAL(T)` | `const T*`, which is null if there is no value. `T` is the type of the host's data (R16.10): `const S*` for a struct `S`, plain or indirect, and `const std::array<U, N>*` for an `ARRAY(U, N)`. |

  A typedef is written as its generated alias, where it has one (R16.9): a parameter of the type `Handle` is a `CobaltRuntimeHandle`. The result is `void`, or the C++ type of the IDL result.
- **R16.25** The function calls the guest's export and returns its result. It builds the payload (R13.11). Every string that host code passes MUST be valid UTF-8 (R6.27): the function sends its bytes as they are. In a build that has DCHECKs enabled, the support code treats a string that is not valid UTF-8 as a fatal error of the host. The data that the arguments refer to MUST stay valid and unchanged until the function returns: the binding reads it when it writes the payload, which is before the call to the guest, or during it, when the guest calls `take` (13.4). The function MUST be called on the instance's thread. It MUST NOT be called while an import of the same instance is running, or while another call from host to guest of that instance is in progress (R7.15). In a build that has DCHECKs enabled, the support code treats a call that breaks this as a fatal error of the host. Another build does not check it.
- **R16.26** The function does nothing, and returns the zero value, if `env` is null: the instance is dead (R15.6) or gone. Host code needs no check of its own before the call. The function also returns the zero value if the instance dies during the call (R15.3).

*Informative.* The support code gives every string and every array that is not empty its own place in the data part of the payload (`PayloadWriter`, in `payload.h`), so no two pieces of data overlap, which is more than R13.11 asks.

*Example.* No interface of the source tree has an export, other than the run functions of `runtime`. The exports here are `on_suspend` and `on_deep_link` of `app` (10.2). From `app_host.h`, the generated header of `app`:
```cpp
// The host is about to suspend the app. `will_resume` says whether the host
// expects to resume it.
// MODULE_EXPORT void on_suspend(bool will_resume);
void cobalt_app_on_suspend(const WasmEnvPtr& env, bool will_resume);

// The app was opened with the link `url`. The result says whether the app
// has taken the link.
// MODULE_EXPORT bool on_deep_link(string url);
bool cobalt_app_on_deep_link(const WasmEnvPtr& env, std::string_view url);
```
Host code that calls them, from a task on the instance's thread, so that no import is running. `env_` is a copy of the `env` of an import, which host code has kept (R16.6):
```cpp
void AppEvents::Suspend(bool will_resume) {
  cobalt_app_on_suspend(env_, will_resume);
}

// Returns whether the app has taken the link.
bool AppEvents::OpenLink(const std::string& url) {
  return cobalt_app_on_deep_link(env_, url);
}
```

### 16.8 Raw functions
A raw function has the Wasm values of Part III as its parameters. Raw functions are the boundary between the generated code and the engine. Host code never uses one (R16.4).
- **R16.27** For each import and export, `<interface>_raw.h` declares a raw function with the same name, in the namespace `raw`. Its parameters are `WasmEnv& env`, then the Wasm parameters of Part III (R12.2, R13.9). Its result is the Wasm result (R11.9), or `void` if there is none. They have these C++ types:

| Wasm type | C++ type |
|---|---|
| `i32` | `uint32_t` |
| `i64` | `uint64_t` |
| `f32` | `float` |
| `f64` | `double` |

  This includes `runtime`: `runtime_raw.h` declares the raw functions of `take` and of the run functions.

  A raw function is called only by generated code, on the instance's thread, and for an instance that is not dead. So it takes the `WasmEnv` itself, and has no check of its own for a dead instance.
- **R16.28** A raw parameter has the name of its IDL parameter. Where an IDL parameter `p` becomes two Wasm parameters, they are named:

| IDL parameter | Raw parameters |
|---|---|
| `string p` | `p`, `p_len` |
| `ARRAY(T) p`, `ARRAY(T)* p` | `p`, `p_count` |

  The payload size of an export is named `payload_size`.
- **R16.29** The raw function of an import is what the engine's import binding (R16.2) calls when the guest calls the import, unless the instance is dead (E5.2 of the engine binding document has the steps). The glue defines it (16.9). The raw function of `take` is the exception: the support code defines it (R16.8).
- **R16.30** The raw function of an export calls the guest's export with the same Wasm values, and returns its result. The engine's export binding defines it (R16.2), so a program is built with the binding of one engine. The engine layer looks the export up when the guest module is instantiated (R14.6), and the raw function uses what it found. The raw function returns the zero value if the instance dies during the call (R15.3). E6.2 of the engine binding document has its steps. Only generated code calls it: the function of the export (16.7), or, for a run function, the glue function that a callback runs (16.9).
- **R16.31** For each indirect struct, `<interface>_host.h` declares its *`guest::` struct*: a struct with the same name, in the namespace `cobalt::wasm::guest`, with the layout of Part III. It is declared where the IDL file declares the struct, after the struct that host code fills (R16.9), which has the comments of the IDL file. A field has the type that R16.10 gives for the guest's memory, with `alignas(8)` where R16.11 has it. The header checks at compile time the size and the alignment of the struct, and the offset of every field, as R16.11 says for a plain struct. Host code of an import reads the struct in place, in the guest's memory (R16.13), and the glue of an export or a callback writes it in a payload (R16.41). A plain struct needs no `guest::` struct: its generated struct already has the layout of Part III (R16.11). Each `guest::` struct is in a `namespace guest { … }` of its own.

*Informative.* Who defines each raw function, and who calls it:

| Raw function of | Defined in | Called by |
|---|---|---|
| an import | `<interface>_glue.cc` | the engine's import binding, when the guest calls the import |
| `take` | the support code | the engine's import binding, when the guest calls `take` |
| an export | the engine's export binding | the export's function in `<interface>_glue.cc` |
| a run function | the engine's export binding | the glue functions that callbacks run |

*Example.* `cobalt/wasm/gen/host/system_raw.h`, with its include guard and its include lines left out:
```cpp
namespace cobalt::wasm::raw {

// Imports: the glue defines these.
void cobalt_system_monotonic_time(WasmEnv& env, uint32_t time);
void cobalt_system_wall_time(WasmEnv& env, uint32_t time);
uint32_t cobalt_system_set_timer(WasmEnv& env,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback);
void cobalt_system_cancel_timer(WasmEnv& env, uint32_t timer);

}  // namespace cobalt::wasm::raw
```
A `*` value and a callback are one `uint32_t` each: an address and an id. `Handle` and `bool` are `uint32_t` too, because a raw function uses Wasm types only. A raw header has no struct, and names no type of an interface.

The raw headers of the same directory have the other kinds. In `drm_raw.h`, a `string` is two raw parameters, `key_system` and `key_system_len` of `cobalt_drm_create_system`, and a buffer is two, `metrics` and `metrics_count` of `cobalt_drm_get_metrics`. In `player_raw.h`, `cobalt_player_seek` has a `uint64_t` for an `i64`, and `cobalt_player_set_volume` has a `double` for an `f64`. `runtime_raw.h` declares the raw functions of `take` and of the four run functions of `runtime.widl` (4.7).

The raw functions of exports are those of `app` (10.2), in its `app_raw.h`. `on_suspend` passes its parameter as a Wasm value: `void cobalt_app_on_suspend(WasmEnv& env, uint32_t will_resume);`. The string of `on_deep_link` is in the payload, so its raw function has one parameter after `env`, `payload_size` (R16.28): `uint32_t cobalt_app_on_deep_link(WasmEnv& env, uint32_t payload_size);`. `ReadyCallback` of `app` has a result, and it runs through the run function `run_i`. The `runtime` of 10.2 declares `run_i`, and the `runtime` of the source tree does not: the `runtime_raw.h` of 10.2 has one more line, `uint32_t cobalt_runtime_run_i(WasmEnv& env, uint32_t id);`.

### 16.9 The glue
The glue is the generated code between the raw functions (16.8) and the functions that host code implements and calls (16.4, 16.6, 16.7). It is built on the support code of 16.2.

*Informative.* The layers that take part in a call, and who writes each:

| Layer | Written by | Knows the engine |
|---|---|---|
| host code | hand | no |
| glue: raw import functions, export functions, the functions that callbacks run | the IDL generator | no |
| support code | hand, once | no |
| engine binding: import binding functions, raw export functions | the engine generator | yes |
| engine layer: instantiation, the env class | hand, once per engine | yes |

- **R16.32** `<interface>_glue.cc` defines the raw function of each import of the interface, the function of each of its exports (16.7), and, in an unnamed namespace, the function that a callback runs (R16.39), for each callback type that an import of the interface takes, and the conversion functions that these need (R16.41). No glue file is generated for `runtime` (R16.8).
- **R16.33** Every local variable of the glue, and every parameter that the glue adds to a function, has a name that ends in an underscore. No IDL name can end in one (R5.1), so none of them clashes with an IDL parameter. `PayloadSize`, `WriteParams`, `DataSize` and `WriteStruct` (R16.37, R16.41) are the exception: their parameters are `writer`, `address` and `value`. No IDL name stands alone in them: each is a member of `value`, of `header_` or of `guest_`.

**Imports**

- **R16.34** The raw function of an import is called by the engine's import binding, for an instance that is not dead (R16.29). It does these steps, in this order:
  1. `DCHECK(env.BeginImport());`. In a build that has DCHECKs enabled, this is a fatal error of the host unless the caller is on the instance's thread and no import of the instance is running already (R7.14, R7.15). In another build it does nothing: a `DCHECK` does not evaluate its argument there.
  2. For each parameter `p`, in order, the code of the table below. A check of `WasmEnv` gives its result: null, or an empty view, if the bytes are not inside the guest's memory. It has then reported the fault (R12.9).
  3. If the code of a parameter has a check, one test for all of them: `if (env.is_dead()) { return 0; }`, or `{ return; }` if there is no result. The import started on an instance that is not dead (R16.29), so `is_dead()` says that a check has failed. The views do not say it: a count of 0 gives an empty view with no fault (R11.7), and an optional argument whose address is 0 is null with no fault (R11.10). After a check that failed, the checks of the parameters that follow still run, and do no harm. An import with no check has no such test.
  4. The `DCHECK`s of R16.43 that read what a check gave.
  5. It calls the host's function, written `cobalt::wasm::<name>`, with `env.GetWeakPtr()` and the arguments of the table. If the import has a result, it keeps it: `const T result_ = …;`, where `T` is the result type of the host's function (R16.13).
  6. `DCHECK(env.EndImport());`, the counterpart of step 1. A return of step 3 does not come here: the instance is dead after a fault, and no import of it runs again (R15.5).
  7. It returns the result: `result_ ? 1 : 0` for `bool`, `static_cast<uint32_t>(result_)` for an enum, and `result_` itself for a number.

  | IDL parameter `p` | Code | Argument |
  |---|---|---|
  | a number type | none | `p` |
  | `bool` | none | `p != 0` |
  | an enum `E` | `const auto p_ = static_cast<E>(p);` `DCHECK(IsValid(p_));` (R16.43) | `p_` |
  | `string` | `const std::string_view p_ = env.GuestString(p, p_len);` | `p_` |
  | `ARRAY(T)`, `T` plain | `const base::span<const T> p_ = env.GuestArray<const T>(p, p_count);` | `p_` |
  | `ARRAY(T)`, `T` not plain | the same, with the type `G` of an element in the guest's memory (R16.10, R16.13) where the row above has `T` | `p_` |
  | `ARRAY(T, N)` | `const std::array<T, N>* p_ = env.GuestValue<const std::array<T, N>>(p);` | `*p_` |
  | a plain struct `S` | `const S* p_ = env.GuestValue<const S>(p);` | `*p_` |
  | an indirect struct `S` | `const guest::S* p_ = env.GuestValue<const guest::S>(p);` | `*p_` |
  | `OPTIONAL(T)` | `const G* p_ = p == 0 ? nullptr : env.GuestValue<const G>(p);`, where `G` is `T` as it is in the guest's memory (R16.10): `T` itself for a plain struct or a fixed-size array, and `guest::S` for an indirect struct `S` | `p_` |
  | a callback type `C` | none | `base::BindRepeating(&RunC, env.GetWeakPtr(), p)` (R16.39) |
  | `T*`, a value | `T* p_ = env.GuestValue<T>(p);` | `p_` |
  | `ARRAY(T)*`, a buffer | `const base::span<T> p_ = env.GuestArray<T>(p, p_count);` | `p_` |

- **R16.35** Every array and every struct that an import receives is one check: of the `p_count` elements of the array, or of the struct, as they are stored in the guest's memory. The glue copies nothing, and has no temporary array: host code is given the guest's memory. The glue reads no address that is stored in those bytes. An element or a field that is a string, a variable-length array, an optional value or an indirect struct reaches host code as it is in memory, with a `guest::` type (R16.10), and what it refers to is checked when host code reads it (R16.36). An indirect struct that is a field of a struct, or an element of an array, lies inside the bytes of the check, and has no check of its own.
- **R16.36** Host code reads a string or an array that is stored in the guest's memory with the three members of `guest::string_view` and of `guest::span<const T>`:
  - `size()` and `empty()` give the count as the guest stored it: for a string, its length in bytes. They read nothing else, and check nothing.
  - `get()` gives the data, in the guest's memory: a `std::string_view`, or a `base::span<const T>`. It finds the env of the current thread, with `Current()` of `WasmEnv`, and checks the address with `GuestString()` or `GuestArray()` (R12.9). If the bytes are not inside the guest's memory, it reports a fault (R15.2) and gives an empty result. It also gives an empty result for a count of 0, with no look at the address (R11.7), on a dead instance, and on a thread that has no env.

  The two types have no `operator[]`, no `begin()` and `end()`, and no conversion to `std::string_view` or to `base::span`: each would be a check that the code does not show. Nothing is remembered: every `get()` checks again. So host code calls `get()` once, and keeps what it gives in a local variable. After a fault, `get()` is empty although `size()` is not 0: code that tests a size and then reads the data tests the size of what `get()` gave.

  Host code MUST call `get()` only while the import that received the value runs (R16.16): the env knows where the guest's memory is only then. In a build that has DCHECKs enabled, the support code treats another call as a fatal error of the host. Another build does not check it.

  Both types are plain structs of two members, `uint32_t address` and `uint32_t count`, with the layout of the pair of 11.3. In a payload the address is an address in the guest's memory too (R13.11): the glue of an export or a callback sets the two members (R16.38), with the address that `PayloadWriter` gives for the data. Host code does not read a payload.

  Host code reads an optional value that is stored in the guest's memory with the one member function of `guest::optional<const T>`:
  - `get()` gives a pointer to the value, in the guest's memory: a `const T*`, which is null if the address is 0. For another address it checks, with `GuestValue()`, that the value is inside the guest's memory (R12.9). If it is not, it reports a fault (R15.2) and gives null. It also gives null on a dead instance, and on a thread that has no env.

  Host code MUST find out whether there is a value from the pointer that `get()` gives, and MUST NOT read the member `address` for it: an address that is not 0 does not say that the value can be read. So the type has no `has_value()`. It has no `operator*` and no `operator->` either, for the reason above, and what the paragraphs above say of `get()` holds for it: host code calls it once, keeps the pointer in a local variable, tests it, and calls it only while the import runs. The type is a plain struct of one member, `uint32_t address`, with the layout of 11.5. The member is for the glue, which sets it in a payload (R16.38).

*Example.* Host code that reads an array of indirect structs in place, written for this document. It is a function for `add_buffers` of `buffer_store` (16.4). `buffers` is the guest's memory, which the glue has checked. `data` of each element is a `guest::span<const uint8_t>`:
```cpp
uint32_t cobalt_buffer_store_add_buffers(
    const WasmEnvPtr& env,
    CobaltRuntimeHandle buffer_store,
    base::span<const guest::CobaltBufferStoreBuffer> buffers,
    base::span<CobaltBufferStoreBufferId> ids) {
  uint32_t added = 0;
  for (const guest::CobaltBufferStoreBuffer& buffer : buffers) {
    // The bytes of the buffer, in the guest's memory. Their address is
    // checked here: after a fault `data` is empty.
    const base::span<const uint8_t> data = buffer.data.get();
    if (data.empty() || added == ids.size()) {
      break;
    }
    ids[added++] = CopyToStore(env, buffer_store, data);
  }
  return added;
}
```

**Exports and callbacks**

- **R16.37** For an export whose parameters are passed in the payload (R13.9), the glue has two structs and two functions, in its unnamed namespace. `f` is the generated name of the export's function:
  - `struct f_params_`: the parameters, as host code passes them. It has one member for each parameter, in order, with the parameter's name and the type that the export's function has for it (R16.24). So a struct and a fixed-size array are `const` references, an optional value is a pointer, and nothing is copied.
  - `struct f_header_`: the header of the payload (R13.11). It has one member for each parameter, in order, with the parameter's name and the type that R16.10 gives for the guest's memory, with `alignas(8)` where R16.11 has it for a member of a plain struct. After it comes `static_assert(sizeof(f_header_) == <size> && alignof(f_header_) == <alignment>);`, with the numbers that the IDL generator works out from R13.11.
  - `size_t PayloadSize(const f_params_& value)`: the payload size. It starts with `size_t size_ = PayloadAlign(sizeof(f_header_));`, adds what the data of each parameter takes (R16.38), and returns `size_`.
  - `void WriteParams(PayloadWriter& writer, const f_params_& value)`: writes the payload. It declares `f_header_ header_;`, and makes room for the header: `const uint32_t header_address_ = writer.Reserve(sizeof(header_));`. The header is the first thing in the payload, so `header_address_` is the address of the payload in the guest's memory. Then it does what `WriteStruct` does for a struct (R16.41): it sets each member and appends its data (R16.38), and writes the header: `writer.Write(header_address_, header_);`. A parameter `p` that is an indirect struct is written after that, in its place in the header: `WriteStruct(writer, header_address_ + uint32_t{offsetof(f_header_, p)}, value.p);`.

  A callback type `C` whose parameters are passed in the payload has the same, before its `RunC` (R16.39), with the names `CParams_` and `CHeader_`: `C` is the generated name of the type. The name of an export's function starts with a lower-case letter, and that of a type with an upper-case one, so no two of these structs have the same name.

  The function of an export does these steps, in this order:
  1. It gets the instance: `WasmEnv* instance_ = env.get();`. If that is null, the instance is dead or gone, and it returns the zero value (R16.26): `if (!instance_) { return <zero value>; }`
  2. `DCHECK(instance_->BeginExport());`. In a build that has DCHECKs enabled, this is a fatal error of the host unless the caller is on the instance's thread, and neither an import of the instance nor another call from host to guest is running (R7.15, R16.23, R16.25). In another build it does nothing.
  3. If the parameters are passed in the payload, it works out the payload size, and writes the payload if it can:
     - `const f_params_ params_{<the parameters, in order>};` and `const size_t size_ = PayloadSize(params_);`
     - *The fast path:* `if (size_ <= instance_->payload_capacity()) { … }`. `payload_capacity()` is the capacity of the guest's buffer, and 0 if the guest has none, so this is the test of R13.13: the payload fits the buffer. Inside it: `PayloadWriter& writer_ = instance_->StartPayloadWrite();`, `WriteParams(writer_, params_);` and `DCHECK(writer_.size() == size_);`. `StartPayloadWrite()` gives the writer that the env has for the buffer, at the start of the buffer (R16.38). The payload is in the guest's memory, and the guest calls no `take`. Steps 4 to 6 follow inside the `if`: the fast path makes the call there and returns, with a plain `return;` if the export has no result.
     - *The slow path*, after that `if`: `instance_->KeepPayloadForTake(size_, base::BindOnce([](const f_params_* value_, PayloadWriter& writer_) { WriteParams(writer_, *value_); }, base::Unretained(&params_)));`. The env keeps the callback, which has the address of `params_` and does not own it: the lambda captures nothing. `take` runs it during the call of step 4, with a writer for the memory that the guest gives (R13.14), and the env has it no more then. `KeepPayloadForTake()` has a `DCHECK` that the payload does not fit the buffer, and one that no other payload waits. A payload is smaller than 4 GB: with more, the guest gets a size that is too small, and the writer stops at the end of the memory that the guest gives, with a `CHECK`.
  4. It calls the export's raw function, which the engine's export binding defines (R16.30), with `*instance_` and then `static_cast<uint32_t>(size_)`. If there is no payload, the arguments after `*instance_` are the parameters: `p ? 1 : 0` for `bool`, `static_cast<uint32_t>(p)` for an enum, and `p` itself for a number. If the export has a result, it keeps it: `const W result_ = …;`, where `W` is the C++ type of the Wasm result (R16.27).
  5. On the slow path, `if (env) { instance_->ClearPayload(); }`: the env drops the callback, if the guest did not call `take` (R16.42). Then, on both paths, `DCHECK(!env || instance_->EndExport());`, the counterpart of step 2. The instance can be dead or gone when the guest has run: `env` is null then, and `instance_` is not used. The env of an instance that died dropped the callback when the fault was reported.
  6. It returns the result: `result_ != 0` for `bool`, `static_cast<E>(result_)` for an enum `E`, and `result_` itself for a number.

  The steps 4 to 6 come after the `if`, once, for both paths. The fast path has no part of the slow path in it: it calls `WriteParams` where it is, and the address of `params_` is given away on the slow path only.

- **R16.38** The table says, for a value `v` that is a parameter, a field of an indirect struct or an element of an array, what its data adds to `size_`, and what is stored in its place. Its place is a member of the header, a member of a `guest::` struct (R16.41), or an element of an array.

  | Type of `v` | Added to `size_` | Stored in its place |
  |---|---|---|
  | a scalar, a plain struct, `ARRAY(T, N)` | nothing | `v` |
  | `string` | `PayloadAlign(v.size())` | `{writer.AppendString(v), static_cast<uint32_t>(v.size())}` |
  | `ARRAY(T)`, `T` plain | `PayloadAlign(v.size_bytes())` | `{writer.Append(v.data(), v.size_bytes()), static_cast<uint32_t>(v.size())}` |
  | an indirect struct | `DataSize(v)` (R16.41) | nothing is stored: `WriteStruct(writer, <the address of its place>, v);` writes it there (R16.41) |
  | `ARRAY(T)`, `T` not plain | `PayloadAlign(v.size() * sizeof(G))`, and then what each element adds, in `for (const auto& e0_ : v) { … }` | `{v_, static_cast<uint32_t>(v.size())}`, after the code below |
  | `OPTIONAL(T)`, `T` a plain struct or a fixed-size array | if there is a value: `PayloadAlign(sizeof(T))` | `{0}`, and then, if there is a value, `{writer.Append(<a pointer to the value>, sizeof(T))}` |
  | `OPTIONAL(S)`, `S` an indirect struct | if there is a value: `PayloadAlign(sizeof(guest::S))`, and then `DataSize(*v)` | `{0}`, and then, if there is a value, `{writer.Reserve(sizeof(guest::S))}`, with `WriteStruct(writer, <its place>.address, *v);` after it |

  `G` is the type of an element of such an array in the guest's memory (R16.10): `guest::string_view`, `guest::span<const U>`, or `guest::S` for an indirect struct `S`. The glue places the elements, as they are in memory, and then writes each of them where the array has it, with its data:
  ```cpp
  const uint32_t v_ = writer.Reserve(v.size() * sizeof(G));
  for (uint32_t i0_ = 0; i0_ < v.size(); ++i0_) {
    // Writes v[i0_] at the address v_ + i0_ * uint32_t{sizeof(G)}.
  }
  ```
  `v_` is the address of the first element, in the guest's memory, and it is what the pair of the array holds. An element that is a string or an array of plain elements is one statement: `writer.Write(<its address>, G{<what the table stores>});`. An element that is an indirect struct is `WriteStruct(writer, <its address>, v[i0_]);`. An element that is again an array whose elements are not plain has the same code once more, and then `writer.Write(<its address>, G{v1_, static_cast<uint32_t>(v[i0_].size())});`. The arithmetic of an address is 32-bit: `sizeof` and `offsetof` are written as `uint32_t{…}`, and the index of a loop is a `uint32_t`. At depth *n* the variables are `v<n>_`, `i<n>_` and `e<n>_`, where the `v` of `v<n>_` is the name of the parameter or of the field that the outermost array is. So the elements of an array come before their data in the payload, as in Example 2 of 13.3.

  An optional value is written in its place as `{0}` first, and what the table has for a value that is there is inside `if (v) { … }`, in `PayloadSize` or `DataSize` and in `WriteParams` or `WriteStruct`. `v` is a pointer if it is a parameter and a `std::optional` if it is a field (R16.10, R16.24): the test and `*v` are written the same for both. A plain value is copied into the data as it is: the pointer to it is `v` for a parameter, and `&*v` for a field. An indirect struct gets its place in the data, and `WriteStruct` writes it there, with its own data after it. The value is stored in the data as it is in memory, so what `PayloadAlign` gets is the size of that: `sizeof(guest::S)` for an indirect struct. The glue has no variable for an optional value: it reads the address back from its place. A value that is there has an address that is not 0, since the header comes first (R11.10).

  `PayloadWriter` places each piece of data, with `Append()`, `AppendString()` and `Reserve()`, at the next multiple of 8, which suits every type (6.12), and `PayloadAlign(n)` is `n` rounded up to a multiple of 8: what a piece of `n` bytes takes. So the sizes of the pieces add up, wherever a piece is, and `PayloadSize` and `DataSize` need no address. Nothing writes the bytes between two pieces, or the padding inside a header or a struct (R6.35): the glue has no `memset`. `Append()` and `AppendString()` copy the bytes into the guest's memory at once. In a build that has DCHECKs enabled, `AppendString()` treats a string that is not valid UTF-8 as a fatal error of the host (R16.25).

  Every place that the glue names to the writer, and every place that the writer gives back, is an address in the guest's memory. A writer is made for the place of a payload: `PayloadWriter(place, address)`, where `place` is the bytes that the guest has for the payload, as the host has them, and `address` is their address in the guest's memory. `Reserve()`, `Append()` and `AppendString()` return the address of the piece that they place, and that is what the glue stores in a pair (R13.11). A piece of 0 bytes takes no room, and its address is the one that the next piece gets: a multiple of 8, and not 0, since the header comes first. `Write(address, value)` fills bytes that `Reserve()` placed. `size()` is the number of bytes of the payload so far. Every write is checked against `place`: a payload that does not fit it is a bug of the glue, and a `CHECK` of `PayloadWriter`.

  The env has one writer for the guest's buffer. `take` makes it for the buffer that the guest gives (R13.14), and `StartPayloadWrite()` starts the next payload at the same address, with `Restart()`. A payload that `take` writes into memory of its own has a writer of its own, for that call. The guest's memory can move when it grows, and the buffer with it. So each time the support code asks the engine layer where the memory is, it tells the writer where the buffer is now: `RefreshGuestMemory()` does both. For a memory that is not fixed, `StartPayloadWrite()` calls it, and so does the start of an import (E4.4 of the engine binding document). For a memory that is fixed, nothing calls it: the buffer is where the writer was last told.

- **R16.39** For each callback type `C` that an import of the interface takes, also one that another interface declares, the glue defines a function `RunC`: `Run`, then the type's generated name. A callback type that imports of two interfaces take has a `RunC` in each of the two glue files; each is in an unnamed namespace, and the two are the same code. A callback type that no import takes has none. Its parameters are `const WasmEnvPtr& env_` and `uint32_t id_`, then those of the callback type (R16.19), and its result is the callback type's result. The raw function of an import binds the first two when it makes the callback (R16.34), so `Run` of the callback calls `RunC` with the rest. `RunC` does the steps of R16.37, with `env_` where R16.37 has `env`, and with `CParams_` for the struct of its parameters. In step 4 it calls the raw run function of the type's signature (R13.7), with `id_` as the first argument after `*instance_`.
- **R16.40** The generated code has no layout number of its own. Sizes and alignments are written with `sizeof` and `alignof`, and the place of a struct inside a header or inside another struct with `offsetof` (R16.37, R16.41). The numbers that the IDL generator works out appear only in `static_assert`s (R16.11, R16.31, R16.37), which stop the build if the compiler's layout is not the layout of Part III.
- **R16.41** For each indirect struct `S` that is passed, directly or inside another type, by an export of the interface or by a callback type that an import of the interface takes, the glue defines two functions. These callback types are the ones that have a `RunC` in the glue file (R16.39): one that another interface declares counts, and one that no import of the interface takes does not.
  - `size_t DataSize(const S& value)`: the bytes that the struct needs in the data of a payload. It starts with `size_t size_ = 0;`, adds what the data of each field takes (R16.38), and returns `size_`. The struct itself is not counted: it lies in the header, or in an array, which is counted there.
  - `void WriteStruct(PayloadWriter& writer, uint32_t address, const S& value)`: writes the struct at `address`, as it is in memory (R16.31), from the struct that host code fills (R16.9). `address` is an address in the guest's memory, of a place in the payload: in the header, in another struct, or in an array. It declares `guest::S guest_;`, sets each field `f` and appends its data (R16.38), and writes the struct: `writer.Write(address, guest_);`. A field that is an indirect struct is written after that, in its place: `WriteStruct(writer, address + uint32_t{offsetof(guest::S, f)}, value.f);`.

  An import needs no counterpart: host code reads the `guest::` struct itself (R16.35).
- **R16.42** The glue keeps nothing of what host code passes: no pointer to it outlives the function of the export, or the `Run` of the callback. `WriteParams` reads the parameters, and the data that they refer to, when it writes the payload: on the fast path before the call to the guest, and on the slow path during it, when the guest calls `take`. So that data MUST stay valid, and unchanged, until the function returns (R16.25). An export's function and a callback's `Run` return after the call to the guest; a callback that is run from a posted task gets its arguments from the task, which owns them until `Run` returns (16.6). On the slow path the env has a callback with the address of `params_`, a local of the function, until `take` has run it. If the guest does not call `take` (R13.13), the env drops the callback before the function returns: the glue tells it to when the guest has returned (R16.37), and a fault does the same for an instance that dies. So the env never has the address after the function has returned, and a `take` then is a fault (R13.16).
- **R16.43** The glue of an import `DCHECK`s each enum value that the guest passes to it (R12.10), with the `IsValid` of R16.9:
  - For a scalar enum argument `p` of the type `E`, it writes `const auto p_ = static_cast<E>(p);` and `DCHECK(IsValid(p_));` before it calls the host's function, and passes `p_` (R16.34).
  - For a plain struct argument that holds an enum, it writes `DCHECK(IsValid(*p_));`.
  - For an argument that is a fixed-size array, or an array of plain elements, that holds an enum, it writes a loop: `for (const auto& e0_ : x) { DCHECK(IsValid(e0_)); }`. `x` is what the glue passes on: `*p_` or `p_`. An array of fixed-size arrays has one loop for each depth of arrays, with the loop variables `e0_`, `e1_` and so on.
  - For an optional argument that names a plain struct or a fixed-size array that holds an enum, it writes what the two cases above have for `*p_`, inside `if (p_) { … }`: there is nothing to check if there is no value.

  The `DCHECK`s of the last three read what a check gave, so they come after the test of `is_dead()` (R16.34), in the order of the parameters. The glue writes none for what it does not look inside: an indirect struct, and an array whose elements are not plain (R16.35). Host code reads their enums in place, and checks what it relies on with `IsValid` (R16.12).

  A glue file that has a `DCHECK` includes `base/check.h`. It writes no `DCHECK` for a `*` value (R16.17, R16.18), and none for the result of an export or a callback (R16.37): on a dead instance that result is the zero value of R15.4, which the enum need not declare. In a build without `DCHECK`s, a `DCHECK` compiles to nothing, so the glue does not check enum values (R12.10).

*Example.* `cobalt/wasm/gen/host/system_glue.cc`, the whole glue file of `system` (10.1), without its licence comment and its first comment. It has two imports with a `*` value (`monotonic_time` and `wall_time`), an import with a `bool` and a callback (`set_timer`), an import whose one parameter is a handle (`cancel_timer`), and the function that a `TimerCallback` runs, which has no payload:
```cpp
#include "base/check.h"
#include "base/functional/bind.h"
#include "cobalt/wasm/gen/host/runtime_raw.h"
#include "cobalt/wasm/gen/host/system_host.h"
#include "cobalt/wasm/gen/host/system_raw.h"
#include "cobalt/wasm/host/core/wasm_env.h"

namespace cobalt::wasm {

namespace {

// typedef void TimerCallback();
void RunCobaltSystemTimerCallback(const WasmEnvPtr& env_, uint32_t id_) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_runtime_run_v(*instance_, id_);
  DCHECK(!env_ || instance_->EndExport());
}

}  // namespace

namespace raw {

// MODULE_IMPORT void monotonic_time(Timestamp* time);
void cobalt_system_monotonic_time(WasmEnv& env, uint32_t time) {
  DCHECK(env.BeginImport());
  CobaltSystemTimestamp* time_ = env.GuestValue<CobaltSystemTimestamp>(time);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_system_monotonic_time(env.GetWeakPtr(), time_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT void wall_time(Timestamp* time);
void cobalt_system_wall_time(WasmEnv& env, uint32_t time) {
  DCHECK(env.BeginImport());
  CobaltSystemTimestamp* time_ = env.GuestValue<CobaltSystemTimestamp>(time);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_system_wall_time(env.GetWeakPtr(), time_);
  DCHECK(env.EndImport());
}

// MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
//                                TimerCallback callback);
uint32_t cobalt_system_set_timer(WasmEnv& env,
                                 uint32_t delay_ms,
                                 uint32_t repeat,
                                 uint32_t callback) {
  DCHECK(env.BeginImport());
  const CobaltRuntimeHandle result_ = cobalt::wasm::cobalt_system_set_timer(
      env.GetWeakPtr(), delay_ms, repeat != 0,
      base::BindRepeating(&RunCobaltSystemTimerCallback, env.GetWeakPtr(),
                          callback));
  DCHECK(env.EndImport());
  return result_;
}

// MODULE_IMPORT void cancel_timer(Handle timer);
void cobalt_system_cancel_timer(WasmEnv& env, uint32_t timer) {
  DCHECK(env.BeginImport());
  cobalt::wasm::cobalt_system_cancel_timer(env.GetWeakPtr(), timer);
  DCHECK(env.EndImport());
}

}  // namespace raw

}  // namespace cobalt::wasm
```
`system` has no string, no array, no struct and no export. Other glue files of the same directory have them. `cobalt_media_can_change_type` in `media_glue.cc` has two strings and a `bool` result. `cobalt_drm_get_metrics` in `drm_glue.cc` has a buffer. In `player_glue.cc`, `cobalt_player_get_preferred_output_mode` has two indirect structs, an enum argument, which it `DCHECK`s (R16.43), and an enum as its result. In `buffer_store_glue.cc`, `cobalt_buffer_store_add_buffers` has an array of indirect structs (R16.35). `RunCobaltPlayerStatusCallback` in `player_glue.cc` runs through `run_vii`, with two Wasm values, and `RunCobaltPlayerErrorCallback` through `run_vi`, with a payload. `cobalt_app_set_tags`, in the `app_glue.cc` of `app` (10.2), has an array of strings.

Two raw functions of imports that receive indirect structs (R16.34, R16.35), from `cobalt/wasm/gen/host/player_glue.cc`. The first has two structs and an enum: three parameters with code, two of them checks, and one test of `is_dead()` after the last. The second has an array of structs: one check of the whole array, and no loop. `drm_info` of each sample, the address of a `guest::CobaltDrmSampleInfo` or 0, is checked when host code reads it (R16.36):
```cpp
// MODULE_IMPORT OutputMode get_preferred_output_mode(
//     Handle drm_system, media::AudioStreamInfo audio_stream_info,
//     media::VideoStreamInfo video_stream_info, OutputMode output_mode);
uint32_t cobalt_player_get_preferred_output_mode(WasmEnv& env,
                                                 uint32_t drm_system,
                                                 uint32_t audio_stream_info,
                                                 uint32_t video_stream_info,
                                                 uint32_t output_mode) {
  DCHECK(env.BeginImport());
  const guest::CobaltMediaAudioStreamInfo* audio_stream_info_ =
      env.GuestValue<const guest::CobaltMediaAudioStreamInfo>(
          audio_stream_info);
  const guest::CobaltMediaVideoStreamInfo* video_stream_info_ =
      env.GuestValue<const guest::CobaltMediaVideoStreamInfo>(
          video_stream_info);
  const auto output_mode_ = static_cast<CobaltPlayerOutputMode>(output_mode);
  DCHECK(IsValid(output_mode_));
  if (env.is_dead()) {
    return 0;
  }
  const CobaltPlayerOutputMode result_ =
      cobalt::wasm::cobalt_player_get_preferred_output_mode(
          env.GetWeakPtr(), drm_system, *audio_stream_info_,
          *video_stream_info_, output_mode_);
  DCHECK(env.EndImport());
  return static_cast<uint32_t>(result_);
}

// ...

// MODULE_IMPORT void write_audio_samples(Handle player,
//                                        ARRAY(AudioSample) samples);
void cobalt_player_write_audio_samples(WasmEnv& env,
                                       uint32_t player,
                                       uint32_t samples,
                                       uint32_t samples_count) {
  DCHECK(env.BeginImport());
  const base::span<const guest::CobaltPlayerAudioSample> samples_ =
      env.GuestArray<const guest::CobaltPlayerAudioSample>(samples,
                                                           samples_count);
  if (env.is_dead()) {
    return;
  }
  cobalt::wasm::cobalt_player_write_audio_samples(env.GetWeakPtr(), player,
                                                  samples_);
  DCHECK(env.EndImport());
}
```
`DataSize` and `WriteStruct` for an indirect struct (R16.41), and what the glue has for a callback type that passes an array of that struct in a payload (R16.37 to R16.39), from `cobalt/wasm/gen/host/drm_glue.cc`:
```cpp
// The bytes that `value` needs in the data of a payload.
size_t DataSize(const CobaltDrmKeyInfo& value) {
  size_t size_ = 0;
  size_ += PayloadAlign(value.key_id.size_bytes());
  return size_;
}

// Writes `value` at `address`, which is in the guest's memory and in a
// payload, and its data at the end of that payload.
void WriteStruct(PayloadWriter& writer,
                 uint32_t address,
                 const CobaltDrmKeyInfo& value) {
  guest::CobaltDrmKeyInfo guest_;
  guest_.key_id = {
      writer.Append(value.key_id.data(), value.key_id.size_bytes()),
      static_cast<uint32_t>(value.key_id.size())};
  guest_.status = value.status;
  writer.Write(address, guest_);
}

// ...

// The parameters of RunCobaltDrmSessionKeyStatusesChangedCallback(), as host
// code passes them.
struct CobaltDrmSessionKeyStatusesChangedCallbackParams_ {
  CobaltRuntimeHandle drm_system;
  base::span<const uint8_t> session_id;
  base::span<const CobaltDrmKeyInfo> keys;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct CobaltDrmSessionKeyStatusesChangedCallbackHeader_ {
  CobaltRuntimeHandle drm_system;
  guest::span<const uint8_t> session_id;
  guest::span<const guest::CobaltDrmKeyInfo> keys;
};
static_assert(sizeof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_) == 20 &&
              alignof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(
    const CobaltDrmSessionKeyStatusesChangedCallbackParams_& value) {
  size_t size_ =
      PayloadAlign(sizeof(CobaltDrmSessionKeyStatusesChangedCallbackHeader_));
  size_ += PayloadAlign(value.session_id.size_bytes());
  size_ += PayloadAlign(value.keys.size() * sizeof(guest::CobaltDrmKeyInfo));
  for (const auto& e0_ : value.keys) {
    size_ += DataSize(e0_);
  }
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(
    PayloadWriter& writer,
    const CobaltDrmSessionKeyStatusesChangedCallbackParams_& value) {
  CobaltDrmSessionKeyStatusesChangedCallbackHeader_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.drm_system = value.drm_system;
  header_.session_id = {
      writer.Append(value.session_id.data(), value.session_id.size_bytes()),
      static_cast<uint32_t>(value.session_id.size())};
  const uint32_t keys_ =
      writer.Reserve(value.keys.size() * sizeof(guest::CobaltDrmKeyInfo));
  for (uint32_t i0_ = 0; i0_ < value.keys.size(); ++i0_) {
    WriteStruct(writer, keys_ + i0_ * uint32_t{sizeof(guest::CobaltDrmKeyInfo)},
                value.keys[i0_]);
  }
  header_.keys = {keys_, static_cast<uint32_t>(value.keys.size())};
  writer.Write(header_address_, header_);
}

// typedef void SessionKeyStatusesChangedCallback(Handle drm_system,
//                                                ARRAY(uint8_t) session_id,
//                                                ARRAY(KeyInfo) keys);
void RunCobaltDrmSessionKeyStatusesChangedCallback(
    const WasmEnvPtr& env_,
    uint32_t id_,
    CobaltRuntimeHandle drm_system,
    base::span<const uint8_t> session_id,
    base::span<const CobaltDrmKeyInfo> keys) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  const CobaltDrmSessionKeyStatusesChangedCallbackParams_ params_{
      drm_system, session_id, keys};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
    DCHECK(!env_ || instance_->EndExport());
    return;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_,
      base::BindOnce(
          [](const CobaltDrmSessionKeyStatusesChangedCallbackParams_* value_,
             PayloadWriter& writer_) { WriteParams(writer_, *value_); },
          base::Unretained(&params_)));
  raw::cobalt_runtime_run_vi(*instance_, id_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env_) {
    instance_->ClearPayload();
  }
  DCHECK(!env_ || instance_->EndExport());
}
```
The function that a callback with a result runs, the functions of two exports, and what the glue has for the payload of the second (R16.37), from `app_glue.cc`, the generated glue of `app` (10.2). A `ReadyCallback` runs through `run_i`, which the `runtime` of 10.2 declares and the `runtime` of the source tree does not. `on_suspend` has no payload, and `on_deep_link` has one:
```cpp
// typedef bool ReadyCallback();
bool RunCobaltAppReadyCallback(const WasmEnvPtr& env_, uint32_t id_) {
  WasmEnv* instance_ = env_.get();
  if (!instance_) {
    return false;
  }
  DCHECK(instance_->BeginExport());
  const uint32_t result_ = raw::cobalt_runtime_run_i(*instance_, id_);
  DCHECK(!env_ || instance_->EndExport());
  return result_ != 0;
}

// The parameters of cobalt_app_on_deep_link(), as host code passes them.
struct cobalt_app_on_deep_link_params_ {
  std::string_view url;
};
// The header of its payload: the parameters, as they are in the guest's
// memory.
struct cobalt_app_on_deep_link_header_ {
  guest::string_view url;
};
static_assert(sizeof(cobalt_app_on_deep_link_header_) == 8 &&
              alignof(cobalt_app_on_deep_link_header_) == 4);

// The size of the payload: the header, and the data.
size_t PayloadSize(const cobalt_app_on_deep_link_params_& value) {
  size_t size_ = PayloadAlign(sizeof(cobalt_app_on_deep_link_header_));
  size_ += PayloadAlign(value.url.size());
  return size_;
}

// Writes the parameters into a payload. It makes room for the header, which
// is the first thing in the payload, and then does what WriteStruct() does
// for a struct: it fills the header, with its data after it, and writes it.
void WriteParams(PayloadWriter& writer,
                 const cobalt_app_on_deep_link_params_& value) {
  cobalt_app_on_deep_link_header_ header_;
  const uint32_t header_address_ = writer.Reserve(sizeof(header_));
  header_.url = {writer.AppendString(value.url),
                 static_cast<uint32_t>(value.url.size())};
  writer.Write(header_address_, header_);
}

// ...

// MODULE_EXPORT void on_suspend(bool will_resume);
void cobalt_app_on_suspend(const WasmEnvPtr& env, bool will_resume) {
  WasmEnv* instance_ = env.get();
  if (!instance_) {
    return;
  }
  DCHECK(instance_->BeginExport());
  raw::cobalt_app_on_suspend(*instance_, will_resume ? 1 : 0);
  DCHECK(!env || instance_->EndExport());
}

// MODULE_EXPORT bool on_deep_link(string url);
bool cobalt_app_on_deep_link(const WasmEnvPtr& env, std::string_view url) {
  WasmEnv* instance_ = env.get();
  if (!instance_) {
    return false;
  }
  DCHECK(instance_->BeginExport());
  const cobalt_app_on_deep_link_params_ params_{url};
  const size_t size_ = PayloadSize(params_);
  if (size_ <= instance_->payload_capacity()) {
    // The payload fits the guest's buffer: it is written there now, and the
    // guest calls no take.
    PayloadWriter& writer_ = instance_->StartPayloadWrite();
    WriteParams(writer_, params_);
    DCHECK(writer_.size() == size_);
    const uint32_t result_ =
        raw::cobalt_app_on_deep_link(*instance_, static_cast<uint32_t>(size_));
    DCHECK(!env || instance_->EndExport());
    return result_ != 0;
  }
  // It does not fit: take writes it, during the call. The callback has the
  // address of `params_`: the env drops it below, before `params_` is gone.
  instance_->KeepPayloadForTake(
      size_, base::BindOnce(
                 [](const cobalt_app_on_deep_link_params_* value_,
                    PayloadWriter& writer_) { WriteParams(writer_, *value_); },
                 base::Unretained(&params_)));
  const uint32_t result_ =
      raw::cobalt_app_on_deep_link(*instance_, static_cast<uint32_t>(size_));
  // The env drops a payload that the guest did not take. A dead instance
  // has done so already (Fault()).
  if (env) {
    instance_->ClearPayload();
  }
  DCHECK(!env || instance_->EndExport());
  return result_ != 0;
}
```

*Example.* The `DCHECK`s of R16.43. A scalar enum argument, from `cobalt/wasm/gen/host/media_glue.cc`:
```cpp
// MODULE_IMPORT int32_t get_video_buffer_budget(VideoCodec codec,
//                                               int32_t resolution_width,
//                                               int32_t resolution_height,
//                                               int32_t bits_per_pixel);
uint32_t cobalt_media_get_video_buffer_budget(WasmEnv& env,
                                              uint32_t codec,
                                              uint32_t resolution_width,
                                              uint32_t resolution_height,
                                              uint32_t bits_per_pixel) {
  DCHECK(env.BeginImport());
  const auto codec_ = static_cast<CobaltMediaVideoCodec>(codec);
  DCHECK(IsValid(codec_));
  const int32_t result_ = cobalt::wasm::cobalt_media_get_video_buffer_budget(
      env.GetWeakPtr(), codec_, resolution_width, resolution_height,
      bits_per_pixel);
  DCHECK(env.EndImport());
  return result_;
}
```
An enum argument next to two indirect structs is `cobalt_player_get_preferred_output_mode`, above: its `DCHECK` is where the argument is cast. The glue has no `DCHECK` for the enums inside the two structs, such as `codec` of `guest::CobaltMediaVideoStreamInfo`, or its `color_metadata`, a plain struct with four enums: host code reads them in place. No import of the source tree has an argument that is a plain struct with an enum, or an array of them.
The `IsValid` functions themselves are in `cobalt/wasm/gen/host/media_host.h`. That of an enum is a `switch` with no `default:`, so the compiler warns if an enumerator is missing from it. That of the plain struct `CobaltMediaColorMetadata` comes after the struct's layout checks. None of its enums is in a fixed-size array, so it is one `return` statement (R16.9):
```cpp
// True for the values that the enum declares.
inline constexpr bool IsValid(CobaltMediaVideoCodec value) {
  switch (value) {
    case COBALT_MEDIA_VIDEO_CODEC_NONE:
    case COBALT_MEDIA_VIDEO_CODEC_H264:
    // ...
    case COBALT_MEDIA_VIDEO_CODEC_AV2:
      return true;
  }
  return false;
}

// ...
// True if all of its enums are declared.
inline constexpr bool IsValid(const CobaltMediaColorMetadata& value) {
  return IsValid(value.primaries) && IsValid(value.transfer) &&
         IsValid(value.matrix) && IsValid(value.range);
}
```

### 16.10 Resources
Host code often keeps something for an instance that the guest names by a number: a timer, a player. Such a thing is a *resource*, and the number is its *handle*. The env of the instance owns the resources of the instance, so that they end with it.

From `cobalt/wasm/host/core/wasm_resource.h`:
```cpp
enum class WasmResourceType : uint16_t {
  kUnknown = 0,  // Not the type of a class: no resource has it.
  kSystemTimer = 1,
  // ...
};

// ...
class WasmResource {
 public:
  // ...
  virtual ~WasmResource();

  // The handle that the env gave it. 0 until the env has it.
  uint32_t handle() const { return handle_; }

  WasmResourceType type() const { return type_; }

 protected:
  // `type` is the value of the class. It is not kUnknown.
  explicit WasmResource(WasmResourceType type);

 private:
  // ...
  virtual void OnWasmEnvShutdown() {}
  // ...
};
```
From `cobalt/wasm/host/core/wasm_env.h`, in the class `WasmEnv`. Each of the four has a comment there:
```cpp
  uint32_t AddResource(std::unique_ptr<WasmResource> resource);
  // ...
  WasmResource* GetResource(uint32_t handle, WasmResourceType type);
  // ...
  void RemoveResource(uint32_t handle, WasmResourceType type);
  // ...
  void AddResourceDependency(uint32_t dependent, uint32_t dependency);
```

- **R16.44** A resource is an object of a class that is derived from `WasmResource`. Each such class has one value of the enum `WasmResourceType`, and gives it to the constructor of `WasmResource`. A new class of resources adds its value to the enum. No class has the value `kUnknown`: the constructor of `WasmResource` treats it as a fatal error of the host.
- **R16.45** `AddResource` gives a resource to the env, which owns it from then on, and returns the resource's handle. A handle is a `uint32_t` that is not 0, and no two resources of an instance have the same handle at the same time. Host code passes the handle to the guest as a value of the IDL: in the source tree, as the typedef `Handle` of `runtime.widl`. An instance has at most 65,536 resources at a time. Adding one more is a fault (15.1), and the result is 0. On a dead instance the result is 0 too. In both cases `AddResource` destroys the resource. `AddResource` treats a null pointer, and a resource that has a handle already, as a fatal error of the host.
- **R16.46** `GetResource(handle, type)` returns the resource with that handle, or null if the instance has no such resource, or if the resource is of another type. A `type` of `kUnknown` is a fatal error of the host, here and in `RemoveResource`. A handle comes from the guest, so it can be any number. Host code MUST get a resource from a handle with `GetResource`, and MUST cast the result only to the class of `type`. What an import does with a handle that names no resource of its type is its own choice: nothing, or a fault.
- **R16.47** `RemoveResource(handle, type)` destroys the resource with that handle. Where `GetResource` returns null, it does nothing. From then on the handle names no resource. A resource MAY remove itself: it is destroyed before `RemoveResource` returns. Removing a resource that another resource depends on (R16.50) is a fault (15.1): `RemoveResource` then destroys nothing, the handle still names the resource, and the resource stays until the instance ends (R16.48).
- **R16.48** When the instance ends, the env calls `OnWasmEnvShutdown()` of every resource that it still has, and then destroys them (R15.7). The function is private: only the env calls it, and a class of resources overrides it. Every resource is told before one is destroyed, and the order among the resources is not defined: a resource that uses another one lets go of it in `OnWasmEnvShutdown()`. A dependency of R16.50 does not set the order either. A resource that host code removes is not told: it is only destroyed.
- **R16.49** A resource is created, used and destroyed on the instance's thread. It MUST NOT keep a `WasmEnv*` or a `WasmEnv&` (R16.6): it keeps a `WasmEnvPtr`, which is null when `OnWasmEnvShutdown()` or its destructor runs at the end of the instance.
- **R16.50** `AddResourceDependency(dependent, dependency)` declares that the resource with the handle `dependent` uses the resource with the handle `dependency`, until `dependent` is removed. A resource that another one depends on can't be removed: R16.47 makes that a fault. So a resource that the platform needs for as long as another one exists is not destroyed first, whatever the order in which the guest destroys the two. Both handles MUST name a resource of the instance, and they MUST differ: host code has them from `AddResource` or has checked them with `GetResource`, in the same call. Any other handle is a fault. A dependency that is declared twice counts twice, and removing `dependent` ends both. Host code MUST NOT declare dependencies that form a cycle: the guest could then remove none of those resources. In the source tree, a player depends on its DRM system, from `cobalt_player_create()` in `player_host.cc`: the platform's player uses the platform's DRM system until the player is destroyed.

*Informative.* A handle has the index of a slot of the env in its low 16 bits, and the generation of that slot in its high 16 bits, as a callback id of the guest binding has (R17.39). The env reuses the slot of a resource that is gone, with the next generation. So a handle of an earlier resource finds nothing, until its slot has been used 65,534 more times. Adding and getting a resource each take constant time. Removing one takes constant time, and a step for each dependency that it has (R16.50).

*Example.* A class of resources, and how the imports of `system` use it. The source tree has the class `Timer` for the value `kSystemTimer`, in `cobalt/wasm/host/system/timer.h`, and `system_host.cc` of the same directory uses it. The example is a shorter class, written for this document. It leaves out what makes the timer run:
```cpp
class SystemTimer final : public WasmResource {
 public:
  static constexpr WasmResourceType kType = WasmResourceType::kSystemTimer;

  explicit SystemTimer(CobaltSystemTimerCallback callback)
      : WasmResource(kType), callback_(std::move(callback)) {}
  // ...
};

// In cobalt_system_set_timer(), which returns the handle of the timer:
return env->AddResource(std::make_unique<SystemTimer>(std::move(callback)));

// In cobalt_system_cancel_timer():
env->RemoveResource(timer, SystemTimer::kType);

// To use a timer: null if `timer` is not the handle of one (R16.46).
auto* found = static_cast<SystemTimer*>(
    env->GetResource(timer, SystemTimer::kType));
```

---

# Part V. The Rust guest binding

Part V defines the Rust code that the IDL generator writes for the guest. The names, signatures and type mappings in it are normative. Section 17.8 defines what the generated glue does. Function bodies in the examples of app code only illustrate.

## 17. The Rust guest binding

### 17.1 Generated files
- **R17.1** For each interface that has declarations (R4.9), `runtime` included, the IDL generator writes three Rust source files, named after the interface. A file has nothing but its first comment if the interface has nothing for it. The first comment says which IDL file the file is generated from, and what it is. It can end with a paragraph that tells how the file is made again, such as "To change this file, change the IDL file and run cobalt/wasm/tools/regen.py.", and a file can have a licence comment before it.

| File | Content | Used by |
|---|---|---|
| `<interface>.rs` | the API: the interface's constants, types and callback types (17.3, 17.5); a function for each import (17.4); the trait for the exports (17.6). Every function body is one call of the glue. | app code |
| `<interface>_raw.rs` | the raw ABI (17.7), which is Wasm values and layouts only: the declaration of each Wasm import, the definition of each Wasm export, and the layout checks of every struct and enum | the glue |
| `<interface>_glue.rs` | the glue (17.8): the code between the two | the two other files |

  `<interface>.rs` is the file that people read, so it has the comment that the IDL file has for each thing that is in it. Above the code for an import, an export or a callback type, `<interface>.rs` and `<interface>_glue.rs` also have the IDL declaration itself as a comment; the run functions of `runtime` have none. `<interface>_raw.rs` has none of these comments.

  The examples of generated Rust code in this document are parts of generated files, as the IDL generator writes them, with their comments and their line breaks: the files of the source tree, in `cobalt/wasm/gen/guest/`, and the files of `app` and of the `runtime` of 10.2, which are not in the source tree. An example leaves out the licence comment and the first comment of a file, and a line `// ...` stands for lines that it leaves out. The examples of app code are written for this document.

*Informative.* These are the three layers of the C++ files of 16.1. Rust needs no engine binding: the Rust compiler makes the Wasm imports and exports itself. An import, an export, a callback type and a struct each use the files like this:

| | `<interface>.rs` has | `<interface>_raw.rs` has | `<interface>_glue.rs` has |
|---|---|---|---|
| an import | the function that app code calls | the declaration of the Wasm import | the function that turns the arguments into Wasm values and calls the Wasm import |
| an export | the function of the trait, which the app implements | the Wasm export, which the host calls | the function that takes the payload and calls the app's function; the macro that connects the app's implementation |
| a callback type | the struct, and its function `new` | nothing: a callback runs through a run function of `runtime` (R13.7) | what `new` does, what dropping the struct does, and what the callback does when the host runs it |
| a struct | the struct | its layout checks | nothing: a struct in a payload is the struct, as the host wrote it (R17.40) |
| an enum | the struct of the enum, and its constants | its layout check | nothing |

A function has the same name in all three files. They are three modules, so the names do not clash: `system::cobalt_system_set_timer`, `system_glue::cobalt_system_set_timer` and `system_raw::cobalt_system_set_timer`.

- **R17.2** The IDL generator also writes `lib.rs`, the root of the binding crate, once for all IDL files. It has `#![no_std]` and `extern crate alloc;` (R17.6). It declares the support files (17.2) and the three files of every interface that has declarations (R17.1) as modules. Only the `<interface>` modules are public, and the two wire types of `wire.rs` (R17.9), which `lib.rs` gives to app code with `pub use wire::{Slice, Str};`. The support modules have `#[allow(dead_code)]`, because the interfaces of a build need not use all of the support code. The binding crate holds nothing else: app code is in another crate, which uses it. The support files MAY be in another directory than `lib.rs`. `lib.rs` then names each of them with a `#[path]` attribute above its `mod` line. In the source tree, the generated files are in `cobalt/wasm/gen/guest/` and the support files in `cobalt/wasm/guest/`, so `lib.rs` has `#[path = "../../guest/wire.rs"]` above `mod wire;`. The modules keep their names in the crate, so nothing else changes.

*Example.* From `cobalt/wasm/gen/guest/lib.rs`: its attribute, the first of the three support modules, and the modules of the first and of the last interface:
```rust
#![no_std]

extern crate alloc;

// Support code. Of it, app code uses the wire types only (R17.6). The
// interfaces of a build need not use all of it.
#[allow(dead_code)]
#[path = "../../guest/callbacks.rs"]
mod callbacks;
// ...

// Generated, three files for each interface. App code sees `<interface>.rs`
// only: `<interface>_raw.rs` and `<interface>_glue.rs` are private.
pub mod drm;
mod drm_glue;
mod drm_raw;
// ...
pub mod system;
mod system_glue;
mod system_raw;
```
- **R17.3** Every generated name follows 5.5. Every declaration of 17.3 to 17.6 in `<interface>.rs` is public. The names differ across interfaces (R5.14), so the items of all interfaces can be brought into one scope. The items of `<interface>_raw.rs` and `<interface>_glue.rs` are visible inside the binding crate only, except the macro of R17.22. A generated file has a `use` line for each thing of another file that it uses, and for nothing else.
- **R17.4** No field or parameter name is a Rust keyword (R5.15), so the generated code writes each name as it is, and has no raw identifier.
- **R17.5** App code uses the `<interface>` modules, and the two wire types (R17.9). It can't use a raw item (17.7), a glue function (17.8) or the rest of the support code (17.2).

### 17.2 Support code
The generated code builds on a small amount of hand-written code, which is the same for every interface. It is three files of the binding crate, in `cobalt/wasm/guest/`. The generated files are in `cobalt/wasm/gen/guest/`, and `lib.rs` (17.1), which is one of them, names each support file with `#[path = "../../guest/<module>.rs"]` (R17.2).

| File | What it is for |
|---|---|
| `wire.rs` | `Str` and `Slice`, the wire types: a string and a variable-length array as they are in memory, and in a payload (11.3, R13.11). They are the types of a field and of an element (R17.9, R17.31). And the compile-time checks that an `Option<&T>` is one address, which is 0 for `None` (R17.31). |
| `callbacks.rs` | `Registry`: the callbacks of one signature that are in use (13.2). It gives a callback its id, and runs the callback of an id. Behind the registries is one table for the whole guest module, which gives out the ids and holds the functions of the callbacks. A registry has only the tag of its signature (R17.41), by which the table knows which registry a callback belongs to. |
| `payload.rs` | `Payload`: gets the payload of a call from the host (13.4), from the buffer that the host has or with `take`, and gives its header, as the host wrote it (R17.33) |

- **R17.6** The support code provides the callback registry, the handling of payloads, and the wire types and the layout check of R17.31. Of it, app code uses the two wire types only (R17.9). It uses the Rust libraries `core` and `alloc` only, so the binding builds with or without the Rust standard library.
- **R17.7** The binding compiles only for 32-bit WebAssembly without threads (R11.1, R14.1). It writes an address as a `u32`, and the support code keeps its state in cells that are correct for one thread only. It is written in the Rust 2021 edition.

### 17.3 Types
- **R17.8** Each declaration of an interface becomes this in `<interface>.rs`:

| IDL declaration | Rust |
|---|---|
| constant | a `pub const` of the matching type; `&str` for a `string` constant. A constant whose type is a typedef has the built-in type that the typedef names, and not the alias (R6.19). |
| enum | a `#[repr(transparent)]` struct with one `u32` field, which only the crate of the binding can name: `pub struct E(pub(crate) u32);`. It derives `Clone`, `Copy`, `PartialEq`, `Eq` and `Debug`. An `impl E` block has one `pub const` of the type `E` for each enumerator, with the name of 5.5, in the order of the IDL file: `pub const PRESENTING: Self = Self(2);`. After them it has `pub const fn raw(self) -> u32`, which gives the number, and is `#[inline]`. |
| typedef of a number type, `bool` or `ARRAY(T, N)`, or of another such typedef | a type alias (`pub type`) |
| typedef of `ARRAY(T)`, or of another such typedef | no type of its own: wherever it is used, the generated code writes the type it names |
| plain struct | a `#[repr(C)]` struct with the same fields in the same order. It derives `Clone`, `Copy` and `Debug`. |
| indirect struct | a `#[repr(C)]` struct with a lifetime, `S<'a>`, with the same fields in the same order. Its strings, arrays and optional values are borrowed. It derives `Clone`, `Copy` and `Debug`. |
| callback type | a struct (17.5) |
- **R17.9** Inside a struct or an array, each type is written like this:

| IDL type | Rust type of a field or element |
|---|---|
| `int32_t`, `uint32_t`, `int64_t`, `uint64_t`, `float`, `double`, `uint8_t` | `i32`, `u32`, `i64`, `u64`, `f32`, `f64`, `u8` |
| `bool` | `bool` |
| enum, struct, typedef | its generated type (R17.8) |
| `ARRAY(T, N)` | `[T; N]` |
| `string` | `Str<'a>` |
| `ARRAY(T)` | `Slice<'a, T>` |
| `OPTIONAL(T)` | `Option<&'a T>` |

  `'a` is the one lifetime parameter of the struct that has the field.

  `Str` and `Slice` are the *wire types*, of `wire.rs` (17.2): a string and an array as the pair of 11.3. A wire type borrows its data for `'a`, as a `&'a str` and a `&'a [T]` do, and copies nothing. App code makes one from a reference: `Str::new(text)` or `text.into()`, and `Slice::new(elements)` or `elements.into()`. It gets the reference with `as_str()` and `as_slice()`. `Str::EMPTY` and `Slice::EMPTY` are an empty string and an empty array: a constant can have them, and it can't call `new()`. A `Str` can be used as a `str`, and a `Slice<T>` as a `[T]`: each dereferences to it. The two words of a wire type are not public. So the wire types that app code with no `unsafe` has are the two empty ones, those that it made from a reference, and those that the host wrote.
- **R17.10** A generated struct, plain or indirect, has exactly the layout of Part III. In an indirect struct, a `Str<'a>` or a `Slice<'a, T>` field is the pair of 11.3, and an `Option<&'a T>` field in the place of the address of 11.5 (R17.31). The generated code checks the layout of every struct at compile time (R17.27).
- **R17.11** Every `u32` is a valid value of the generated type of an enum (R6.10). App code reads the number with `e.raw()`. It can't make a value of a number: the field is not public, so the values that app code has are the constants of the type and the values that the host gave it. So app code that has no `unsafe` sends only declared values (R6.10), and values that the host has sent. The type derives `PartialEq` and `Eq`, so its constants can be the patterns of a `match`. Such a `match` needs a `_` arm.

*Example.* An indirect struct, an enum and a plain struct, from `cobalt/wasm/gen/guest/drm.rs`. `drm.widl` has `typedef ARRAY(uint8_t) KeyId;`, which gets no type of its own: the field `KeyId key_id` of `KeyInfo` is a `Slice<'a, u8>`.
```rust
// A key of a session, and its status.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmKeyInfo<'a> {
    pub key_id: Slice<'a, u8>,
    pub status: CobaltDrmKeyStatus,
}

// The encryption scheme of a sample, as ISO/IEC 23001 part 7 defines it.
#[repr(transparent)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct CobaltDrmEncryptionScheme(pub(crate) u32);

impl CobaltDrmEncryptionScheme {
    pub const AES_CTR: Self = Self(0);
    pub const AES_CBC: Self = Self(1);

    // The number of the value, as it is on the wire.
    #[inline]
    pub const fn raw(self) -> u32 {
        self.0
    }
}

// The encryption pattern of a sample, as ISO/IEC 23001 part 7 defines it.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CobaltDrmEncryptionPattern {
    pub crypt_byte_block: u32,
    pub skip_byte_block: u32,
}
```
A typedef of a number type is an alias: `typedef int64_t Timestamp;` of `system` (10.1) is `pub type CobaltSystemTimestamp = i64;` in `system.rs`. A constant whose type is a typedef does not have the alias as its type: `const Handle INVALID_HANDLE = 0;` of `runtime` (4.7) is `pub const COBALT_RUNTIME_INVALID_HANDLE: u32 = 0;` in `runtime.rs`. A fixed-size array is in the struct itself: the field `ARRAY(float, 12) custom_primary_matrix` of `ColorMetadata` in `media.widl` is `pub custom_primary_matrix: [f32; 12]` in `media.rs`.

### 17.4 Imports
- **R17.12** For each import of an interface other than `runtime`, `<interface>.rs` has a public function with the import's generated name. It has one parameter for each IDL parameter, with the same name and this type:

| IDL parameter | Rust parameter |
|---|---|
| a number type | `i32`, `u32`, `i64`, `u64`, `f32` or `f64` |
| `bool` | `bool` |
| an enum, or a typedef of a scalar type | its generated type |
| `string` | `&str` |
| `ARRAY(T)` | `&[T]` |
| `ARRAY(T, N)` | `&[T; N]` |
| a plain struct `S` | `&S` |
| an indirect struct `S` | `&S<'_>` |
| `OPTIONAL(T)` | `Option<&T>`, with the reference that a row above has for `T`: `Option<&S<'_>>` for an indirect struct `S`. `None` says that there is no value. |
| a callback type `C` | `&C` |
| `T*`, a value (R6.38) | `&mut T` |
| `ARRAY(T)*`, a buffer (R6.39) | `&mut [T]` |

  A typedef is written as its generated alias, where it has one (R17.8): a parameter of the type `Handle` is `CobaltRuntimeHandle`, and one of the type `Timestamp*` is `&mut CobaltSystemTimestamp`. An element of an array is written as R17.9 says, and a lifetime is not written in a parameter: `ARRAY(string)` is `&[Str<'_>]`, `ARRAY(ARRAY(T))` is `&[Slice<'_, T>]`, and an array of an indirect struct `S` is `&[S<'_>]`. The result is `()`, or the Rust type of the IDL result.
- **R17.13** The function is safe to call. It passes its arguments as chapter 12 says, and calls the Wasm import (R17.35).
- **R17.14** For an `ARRAY(T)*` parameter, the buffer is the slice that the caller passes. When the import returns, the slice holds what the host left. Its length does not change.
- **R17.15** The Wasm import itself is declared in `<interface>_raw.rs` (R17.25), with the import namespace and name of R12.1. App code can't call it.

*Example.* The function of `MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat, TimerCallback callback);` of `system` (10.1), from `cobalt/wasm/gen/guest/system.rs`:
```rust
#[inline]
pub fn cobalt_system_set_timer(
    delay_ms: u32,
    repeat: bool,
    callback: &CobaltSystemTimerCallback,
) -> CobaltRuntimeHandle {
    system_glue::cobalt_system_set_timer(delay_ms, repeat, callback)
}
```
The other types of parameters are in these functions. In the same file, `cobalt_system_monotonic_time` takes `time: &mut CobaltSystemTimestamp` for `Timestamp* time`. In `player.rs`, `cobalt_player_update_audio_stream_info` takes an indirect struct, `stream_info: &CobaltMediaAudioStreamInfo<'_>`, and `cobalt_player_get_preferred_output_mode` returns the enum `CobaltPlayerOutputMode`. In `buffer_store.rs`, `cobalt_buffer_store_add_buffers` takes an array of indirect structs, `buffers: &[CobaltBufferStoreBuffer<'_>]`. In `drm.rs`, `cobalt_drm_get_metrics` takes a buffer, `metrics: &mut [u8]`. In `app.rs`, the generated API of `app` (10.2), `cobalt_app_set_tags` takes an array of strings, `tags: &[&str]`.

### 17.5 Callbacks
- **R17.16** For each callback type, `<interface>.rs` has a public struct with the type's generated name, and a function `new` that makes one from a closure. For `typedef void ErrorCallback(Handle player, Error error, string message);`, from `cobalt/wasm/gen/guest/player.rs`:
  ```rust
  pub struct CobaltPlayerErrorCallback {
      pub(crate) id: u32,
  }

  impl CobaltPlayerErrorCallback {
      pub fn new(
          f: impl FnMut(CobaltRuntimeHandle, CobaltPlayerError, &str) + 'static,
      ) -> CobaltPlayerErrorCallback {
          player_glue::new_cobalt_player_error_callback(f)
      }
  }
  ```
  The closure's parameters are those of the callback type, with the types of 17.6, and its result is the callback type's result.
- **R17.17** `new` registers the closure. The callback is *in use* (13.2) from then until the struct is dropped. Dropping the struct drops the closure. If the closure is running (R17.19), it is dropped when its call returns.
- **R17.18** A callback is passed to an import by reference (R17.12). The guest keeps the struct for as long as the host may run the callback.
- **R17.19** The struct can't be cloned. A callback MAY be created or dropped while a callback is running, including the one that is running: its current call still finishes.
- **R17.20** The closure's `&str`, slice, array and struct arguments, and what they refer to, are valid only during the call (R7.13).

*Informative.* The host never runs a callback or calls an export while the guest is inside a call to an import (R7.15). So a closure, or an export function, never starts while other app code is in the middle of its work.

*Example.* `CobaltSystemTimerCallback` in `system.rs` is the struct of a callback type with no parameters and no result. `CobaltAppReadyCallback` in `app.rs`, the generated API of `app` (10.2), is that of one with a result: its `new` takes `f: impl FnMut() -> bool + 'static`. The app code in 17.6 makes a callback and keeps it.

### 17.6 Exports
- **R17.21** For each interface that declares exports, other than `runtime`, `<interface>.rs` has a trait named `Cobalt<Interface>Exports`. It has one function for each export, with the export's generated name and no `self` parameter. Its parameters have the names of the IDL parameters and these types:

| IDL parameter | Rust parameter |
|---|---|
| a number type | `i32`, `u32`, `i64`, `u64`, `f32` or `f64` |
| `bool` | `bool` |
| an enum, or a typedef of a scalar type | its generated type |
| `string` | `&str` |
| `ARRAY(T)` | `&[T]` |
| `ARRAY(T, N)` | `&[T; N]` |
| a plain struct `S` | `&S` |
| an indirect struct `S` | `&S<'_>` |
| `OPTIONAL(T)` | `Option<&T>`, with the reference that a row above has for `T`. It is `None` if there is no value. |

  A typedef is written as its generated alias, where it has one (R17.8): a parameter of the type `Handle` is `CobaltRuntimeHandle`. An element of an array is written as R17.9 says, and a lifetime is not written in a parameter: `ARRAY(string)` is `&[Str<'_>]`, `ARRAY(ARRAY(T))` is `&[Slice<'_, T>]`, and an array of an indirect struct `S` is `&[S<'_>]`. The result is `()`, or the Rust type of the IDL result.
- **R17.22** For each interface that declares exports, other than `runtime`, `<interface>_glue.rs` defines a macro, `cobalt_<interface>_exports!`, with `#[macro_export]`, and `<interface>.rs` makes it public: `pub use crate::cobalt_<interface>_exports;`. The app implements the trait for a type of its own, and invokes the macro once with that type. The macro connects the trait's functions of that type to the Wasm exports of the interface (R13.1), which are always defined (R17.26, R17.37). The app MUST invoke the macro of every interface in the binding crate that has exports: a guest module in which one is not invoked can't be instantiated.
- **R17.23** The `&str`, slice, array and struct arguments, and what they refer to, are valid only during the call (R7.13).
- **R17.24** `take` and the run functions are internal to the binding. The generated files of `runtime` define the run functions (R17.41), and the support code calls `take` (4.7). App code does neither: `runtime.rs` has the interface's constants and types, and no function.

*Example.* No interface of the source tree declares an export other than the run functions of `runtime`, so the example is `app` (10.2). The trait, from `app.rs`, the generated API of `app`:
```rust
pub trait CobaltAppExports {
    // The host is about to suspend the app. `will_resume` says whether the host
    // expects to resume it.
    // MODULE_EXPORT void on_suspend(bool will_resume);
    fn cobalt_app_on_suspend(will_resume: bool);
    // The app was opened with the link `url`. The result says whether the app
    // has taken the link.
    // MODULE_EXPORT bool on_deep_link(string url);
    fn cobalt_app_on_deep_link(url: &str) -> bool;
}
```
App code that implements the trait, and that sets a timer of `system` (10.1) with a callback (17.5). It is in another crate than the binding, and has brought the items of the modules `app`, `runtime` and `system` into scope:
```rust
struct App;
impl CobaltAppExports for App {
    fn cobalt_app_on_suspend(_will_resume: bool) {}
    fn cobalt_app_on_deep_link(url: &str) -> bool {
        url.starts_with("https://") // `url` is valid only during the call (R17.23).
    }
}
cobalt_app_exports!(App);

// The caller keeps the callback until it has cancelled the timer (R17.18).
fn start_timer() -> (CobaltRuntimeHandle, CobaltSystemTimerCallback) {
    let on_tick = CobaltSystemTimerCallback::new(|| { /* Runs on the instance's thread. */ });
    (cobalt_system_set_timer(500, true, &on_tick), on_tick)
}
```

### 17.7 Raw items
`<interface>_raw.rs` has the raw ABI of the interface (Part III): Wasm values and layouts only.

- **R17.25** For each import, `<interface>_raw.rs` declares the Wasm import: a function in an `unsafe extern "C"` block that has `#[link(wasm_import_module = "cobalt_<interface>")]`, with `#[link_name = "<name>"]`, where `<name>` is the import's declared name (R12.1). The Rust function has the import's generated name. Its parameters are the Wasm parameters of Part III (R12.2), with the names of R16.28, and its result is the Wasm result (R11.9). It is visible in the binding crate only. A Wasm value has this Rust type, here and in every raw item:

| Wasm type | Rust type |
|---|---|
| `i32` | `u32` |
| `i64` | `u64` |
| `f32` | `f32` |
| `f64` | `f64` |

- **R17.26** For each export, and for each run function of `runtime`, `<interface>_raw.rs` defines the Wasm export (R13.1): a `#[unsafe(no_mangle)] pub extern "C"` function with the export's generated name, the Wasm parameters of R13.9, with the names of R16.28, and the Wasm result. Its body is one call of the glue function of the same name (R17.36, R17.41). The Wasm exports are defined whether or not the app invokes the macro of R17.22, so a guest module that has the binding exports every export of the IDL files (R14.4).
- **R17.27** For each struct of the interface, plain or indirect, `<interface>_raw.rs` has an unnamed `const` block that checks, with the numbers that the IDL generator computes from Part III: the size and the alignment of the struct, and the offset of each field. For each type `T` that an `OPTIONAL` of the interface names, in a field or in a parameter, it has `const _: () = assert_option_layout::<T>();`, which checks that an `Option<&T>` is one address (R17.31): each type once, in the order in which the IDL file first names it so, also if another interface declares it. A check that fails stops the build.

*Informative.* The size and the alignment alone would not find two fields of the same size in the wrong order. The checks add nothing to the guest module: the compiler evaluates them and keeps no code for them.

*Example.* `cobalt/wasm/gen/guest/system_raw.rs`, the raw ABI of `system` (10.1), whole, without its licence comment and its first comment. `system` has imports only, and no struct and no enum:
```rust
// Imports: the Wasm imports of the guest module.
#[link(wasm_import_module = "cobalt_system")]
unsafe extern "C" {
    #[link_name = "monotonic_time"]
    pub(crate) fn cobalt_system_monotonic_time(time: u32);
    #[link_name = "wall_time"]
    pub(crate) fn cobalt_system_wall_time(time: u32);
    #[link_name = "set_timer"]
    pub(crate) fn cobalt_system_set_timer(delay_ms: u32, repeat: u32, callback: u32) -> u32;
    #[link_name = "cancel_timer"]
    pub(crate) fn cobalt_system_cancel_timer(timer: u32);
}
```
The layout check of the indirect struct `KeyInfo` of `drm` (17.3), from `cobalt/wasm/gen/guest/drm_raw.rs`. Its field `key_id`, a `Slice<'a, u8>`, is the pair of 11.3 and has 8 bytes, so `status` is at 8:
```rust
const _: () = {
    assert!(size_of::<CobaltDrmKeyInfo>() == 12 && align_of::<CobaltDrmKeyInfo>() == 4);
    assert!(offset_of!(CobaltDrmKeyInfo, key_id) == 0);
    assert!(offset_of!(CobaltDrmKeyInfo, status) == 8);
};
```
In the same file, `cobalt_drm_get_metrics` has two Wasm parameters for the buffer, `metrics: u32, metrics_count: u32`. In `player_raw.rs`, `cobalt_player_seek` has `seek_to_timestamp: u64` for an `int64_t`, and `cobalt_player_set_volume` has `volume: f64` for a `double`. A Wasm export of `app` (10.2), from `app_raw.rs`, the generated raw ABI of `app`:
```rust
#[unsafe(no_mangle)]
pub extern "C" fn cobalt_app_on_deep_link(payload_size: u32) -> u32 {
    app_glue::cobalt_app_on_deep_link(payload_size)
}
```

### 17.8 The glue
The glue is the generated code between the API (17.3 to 17.6) and the raw items (17.7). It is built on the support code of 17.2. The examples of this section are parts of the generated files in `cobalt/wasm/gen/guest/`, and, for what no interface of the source tree has, of the generated files of `app` and of the `runtime` of 10.2.

*Informative.* An import, `cobalt_system_set_timer`, where the guest calls the host:

| Step | File | Function |
|---|---|---|
| 1. The app calls the API function. | app code | `cobalt_system_set_timer(500, true, &on_tick)` |
| 2. The API function calls the glue, with the same arguments. | `system.rs` | `system::cobalt_system_set_timer(delay_ms: u32, repeat: bool, callback: &CobaltSystemTimerCallback) -> CobaltRuntimeHandle` |
| 3. The glue turns the arguments into Wasm values. | `system_glue.rs` | `system_glue::cobalt_system_set_timer(…)`, with the same parameters |
| 4. It calls the raw import, which is the Wasm import `cobalt_system.set_timer`. | `system_raw.rs` | `system_raw::cobalt_system_set_timer(delay_ms: u32, repeat: u32, callback: u32) -> u32` |

An export, `cobalt_app_on_suspend` of `app` (10.2), where the host calls the guest:

| Step | File | Function |
|---|---|---|
| 1. The host calls the Wasm export, which is always defined. | `app_raw.rs` | `cobalt_app_on_suspend(will_resume: u32)` |
| 2. It calls the glue, which turns the Wasm values into Rust types. | `app_glue.rs` | `app_glue::cobalt_app_on_suspend(will_resume: u32)` |
| 3. The glue calls the app's function. It is a link symbol, which the glue declares and the macro defines. | `app_glue.rs` | `__cobalt_app_on_suspend(will_resume: bool)` |
| 4. That calls the app's implementation of the trait. | app code | `CobaltAppExports::cobalt_app_on_suspend(will_resume: bool)` |

- **R17.28** `<interface>_glue.rs` has: the glue function of each import (R17.35) and of each export (R17.36); for each callback type, the function that makes a callback, and what dropping one does (R17.38); and the declarations of the app's functions, with the macro that defines them (R17.37). It has nothing for a struct or an enum (R17.40).
- **R17.29** The glue uses these names:
  - Everything that the glue adds inside a function has a name that ends in an underscore: `payload_`, `header_`, `at_`, `element_`, `result_`, and `f_` for the closure of a callback (R17.38). No IDL name ends in one (R5.1), so none clashes with a parameter. This is the rule of the C++ glue (R16.33). The size of a payload is a Wasm parameter, not a name that the glue adds: it is `payload_size`, as in the raw function (R16.28).
  - The glue function of an import or an export has the generated name of the import or export (5.5), as the API function and the raw function have.
  - The glue function that makes a callback is named `new_cobalt_<interface>_<name>`, where `<name>` is the words of the callback type's declared name in lower case, joined by underscores (R5.13): `new_cobalt_player_error_callback` for `ErrorCallback` of `player`. No generated name starts with `new_`.
  - The link symbol of the app's function for an export (R17.37) is `__` and then the export's generated name: `__cobalt_app_on_suspend`. It does not start with `cobalt_`, so R14.5 does not apply to it, and no generated name starts with `__`. App code never writes it.

**How data is passed**

- **R17.30** An import passes every argument where it is. The glue builds nothing and copies nothing: a `&str`, a `&[T]` of any element type, a struct, plain or indirect, a fixed-size array, and a `*` value or buffer are passed by their own address (chapter 12), and the host reads the app's memory. For a `&str` and a `&[T]`, the glue passes the address and the count that the reference gives, with `as_ptr()` and `len()`. This includes an array of strings, an array of structs, and a struct that has strings and arrays in it: each string and each array in them is a wire type (R17.9), which is the pair that the host reads. An empty string or array has a count of 0 and an address that carries no information (R11.7). An optional argument is passed as the address of its value, or as 0 for `None` (R11.10).
- **R17.31** In the guest's memory, a string and a variable-length array of a struct, of an array or of a payload MUST be the pair of 11.3: 8 bytes, aligned to 4, the address and then the count. The wire types `Str` and `Slice` (R17.9) are that pair: each is a `#[repr(C)]` struct of the two words, a layout that the Rust language defines, and the support code checks its size and alignment at compile time. The binding does not use the layout of a `&str` or of a `&[T]`, which the language does not define. It makes a wire type from the address and the count that a reference gives, and a reference from a wire type with `core::slice::from_raw_parts`, and for a string with `core::str::from_utf8_unchecked` (R17.34).

  An `Option<&T>` MUST be the address of 11.5: 4 bytes, aligned to 4, and 0 for `None`. The Rust language defines this layout. The binding checks it at compile time all the same: in the support code that `None` is 0, and in the raw files the size and the alignment for each type that an `OPTIONAL` names (R17.27).

- **R17.32** When an export or a callback has a payload, the binding finds it in memory of the guest whose address is a multiple of 8 (13.4): in the buffer that the host has, if the payload fits it, and else with one call to `take`. That memory lives until the export or callback returns.

*Informative.* The support code has one buffer for payloads, from the heap (`payload.rs`). It has no block until the first payload. When a payload does not fit, the support code frees the block that the buffer has, allocates one of 8 KB, doubled until the payload fits, and calls `take` with it and its size: the host has the new one from then on (R13.14). The host writes nothing between the two, so the block before can go first. The buffer has at most 128 KB, and never gets smaller. A payload of more than 128 KB is taken into a block of its own, with a capacity of 0, which is freed when the call ends. At most one call from host to guest is in progress (R7.15), so one buffer is enough, and one payload at a time is in it. The support code does not check that: it finds a payload that fits with one compare of its size with the size of the buffer. A host that called the guest while a call with a payload is in progress would write over that payload; the host checks R7.15 itself, in a build that has DCHECKs (R16.37).

- **R17.33** The glue changes nothing in a payload. The host writes a string or a variable-length array into a payload as its address in the guest's memory and a count (R13.11), and that is what a `Str` or a `Slice` is in the guest (R17.31). So a payload holds the Rust values as the host wrote it:
  - The header is a struct with one member for each parameter. A string or an array is its wire type there, and any other member has the Rust type that the app's function takes. An indirect struct in the payload is the struct of the API (R17.10). That holds at any depth: in the header, in a struct, and in the elements of an array. The glue reads the start of the payload as the header (R17.36). For a string or an array of the header, it gives the app's function the reference that the wire type makes, from the address and the count that the host wrote. It has no other code for what the payload holds.
  - With a count of 0, a string or an array is empty. Its address is not 0 and is aligned (R13.11), as Rust asks of a reference, and nothing is read at it.
  - An optional value is an `Option<&T>` as the host wrote it: `None` for the address 0, and else a reference to the value, which is in the payload (R13.11).
  - Every argument is a view into the payload, also a scalar one: a function with a payload has all of its parameters there (R13.9). Nothing is copied or allocated, whatever the payload holds.

*Informative.* So the glue of a payload takes the same time whatever the payload holds: it has no loop over an array. The host has that loop, where it writes each pair (R16.38).

- **R17.34** The binding trusts the host for what it receives. It builds a `&str` from received bytes without checking them (R6.27). It reads a `bool` byte as a `bool` (R6.4). It uses the addresses and counts of a payload as they are (R13.11), and does not check that they lie inside the payload. The support code checks that the header fits the payload size, in every build, and nothing more.

*Informative.* In Rust, a `bool` that is not 0 or 1, and text that is not UTF-8, are undefined behaviour: the guest does not stop at a defined point, as it does with a panic. An enum value is never undefined behaviour: the generated type is a `u32` (R17.8).

**Imports**

- **R17.35** The body of the function of an import in `<interface>.rs` (R17.12) is one call: it calls the glue function of the same name, with the same arguments. Both functions have `#[inline]`: the compiler can then put their code where app code calls the function, also when the app's crate is built without link-time optimization, and the app code then calls the Wasm import itself. The glue function calls the Wasm import (R17.25) with the raw arguments of this table, and returns the result: `result_ != 0` for `bool`, `E(result_)` for an enum `E`, `result_ as i32` or `result_ as i64` for a signed number, whose raw type differs, and the number itself otherwise.

| IDL parameter `p` | Raw arguments |
|---|---|
| a number type | `p`, with `as` where the raw type differs: `p as u32` for an `i32` |
| `bool` | `p as u32` |
| an enum | `p.0` |
| `string` | `p.as_ptr() as u32, p.len() as u32` |
| `ARRAY(T)`, for any `T` | `p.as_ptr() as u32, p.len() as u32` |
| `ARRAY(T, N)` | `p.as_ptr() as u32` |
| a struct `S`, plain or indirect | `p as *const S as u32` |
| `OPTIONAL(T)` | `p.map_or(0, \|v_\| v_ as *const S as u32)` for a struct `S`, and `p.map_or(0, \|v_\| v_.as_ptr() as u32)` for a fixed-size array |
| a callback type | `p.id` |
| `T*`, a value | `p as *mut T as u32` |
| `ARRAY(T)*`, a buffer | `p.as_mut_ptr() as u32, p.len() as u32` |

*Example.* The glue function of `set_timer` of `system` (17.4), from `cobalt/wasm/gen/guest/system_glue.rs`. It passes the number as it is, the `bool` as `repeat as u32` and the callback as `callback.id`, and its result needs no conversion:
```rust
#[inline]
pub(crate) fn cobalt_system_set_timer(
    delay_ms: u32,
    repeat: bool,
    callback: &CobaltSystemTimerCallback,
) -> CobaltRuntimeHandle {
    unsafe { system_raw::cobalt_system_set_timer(delay_ms, repeat as u32, callback.id) }
}
```
In the same file, `cobalt_system_monotonic_time` passes its `T*` value as `time as *mut CobaltSystemTimestamp as u32`. In `player_glue.rs`, `cobalt_player_get_preferred_output_mode` passes each of its two indirect structs at its own address and its enum as `output_mode.0`, and returns `CobaltPlayerOutputMode(result_)`, and `cobalt_player_seek` passes `seek_to_timestamp as u64`. In `buffer_store_glue.rs`, `cobalt_buffer_store_create` passes `max_size as u32`. In `drm_glue.rs`, `cobalt_drm_get_metrics` passes its buffer as `metrics.as_mut_ptr() as u32` and `metrics.len() as u32`, and returns `result_ as i32`. In `app_glue.rs`, the generated glue of `app` (10.2), `cobalt_app_set_tags` passes an array of strings as any other array, as `tags.as_ptr() as u32` and `tags.len() as u32`.

**Exports**

- **R17.36** The glue function of an export does these steps:
  1. If the export has a payload (R13.9):
     - it declares the header as a local `#[repr(C)] struct Header_`, with one member for each parameter, and checks its size and alignment at compile time. The struct has a lifetime parameter, `Header_<'a>`, if a member is a string, a variable-length array, an optional value or an indirect struct;
     - `let payload_ = unsafe { Payload::take(payload_size) };`. This gets the payload (R17.32): it is in the buffer already, or `Payload::take()` calls `take`. `Payload::take()` is an unsafe function, because no other payload may be in use when it is called: a call from the host takes its payload once, and such calls do not nest (R7.15);
     - `let header_ = unsafe { payload_.header::<Header_<'_>>() };`, which gives a reference to the header where it is, at the start of the payload. The host wrote it as that struct (R17.33).
  2. It calls the app's function, `__<name>(…)` (R17.37), with the arguments of the table.
  3. It returns the result: `result_ as u32` for `bool` and for an `i32`, `result_.0` for an enum, `result_ as u64` for an `i64`, and the number itself otherwise.

  | Parameter `p` | Member of `Header_` | Argument |
  |---|---|---|
  | a number type, `bool`, an enum | the Rust type | `header_.p` |
  | `string` | `Str<'a>` | `header_.p.as_str()` |
  | `ARRAY(T)` | `Slice<'a, U>`, where `U` is the Rust type of `T` (R17.9) | `header_.p.as_slice()` |
  | `ARRAY(T, N)` | `[T; N]` | `&header_.p` |
  | a plain struct `S` | `S` | `&header_.p` |
  | an indirect struct `S` | `S<'a>` | `&header_.p` |
  | `OPTIONAL(T)` | `Option<&'a U>`, where `U` is the Rust type of `T` (R17.9) | `header_.p` |

  Without a payload, the arguments come from the raw parameters: `p != 0` for `bool`, `E(p)` for an enum, `p as i32` or `p as i64` for a signed number, and `p` itself for any other number.
- **R17.37** For each export, `<interface>_glue.rs` declares the app's function: `safe fn __<name>(…)`, in an `unsafe extern "Rust"` block, where `<name>` is the export's generated name. It has the parameters and the result of the trait's function (R17.21). The macro `cobalt_<interface>_exports!` (R17.22) defines each of them, with `#[unsafe(no_mangle)]`, as a call of the trait's function of the app's type. It defines them in an unnamed `const` block, with the IDL parameter names and an underscore added. It writes a built-in type by its plain name, such as `u32`, `bool` and `&str`, a generated type and the trait by their path from the binding crate, `$crate::<interface>::<name>`, and a wire type as `$crate::Str` or `$crate::Slice`. The linker then connects the glue to the app's implementation.

*Informative.* The arguments point into the payload, which lives until the glue function returns. The app's function takes them for any lifetime, so the compiler does not let it keep a `&str`, a slice or a struct (R17.23). What the app has to do, and what happens if it does not:

| The app… | Result |
|---|---|
| implements the trait and invokes the macro | the exports call its functions |
| leaves out a function of the trait, or gives it other parameters | compile error |
| invokes the macro twice | compile error: the symbol is already defined |
| does not invoke the macro of an interface | the module is built, with an import `env.__cobalt_<interface>_<name>` for each export of that interface. No host provides it, so the module can't be instantiated. |

The last row holds for every interface in the binding crate that has exports, also one that the app does not otherwise use (R17.22). The app's functions also appear among the exports of the guest module, under their link symbols. The host ignores them, as it ignores any export that it does not know.

*Example.* The exports of `app` (10.2): `on_suspend` has no payload, and `on_deep_link` has one, with a string in it, and a `bool` result. Their Wasm exports are in `app_raw.rs` (17.7), and the trait is in `app.rs` (17.6), with app code that implements it and invokes the macro. The declarations of the app's functions, the two glue functions and the macro, from `app_glue.rs`, the generated glue of `app`:
```rust
unsafe extern "Rust" {
    safe fn __cobalt_app_on_suspend(will_resume: bool);
    safe fn __cobalt_app_on_deep_link(url: &str) -> bool;
}

// MODULE_EXPORT void on_suspend(bool will_resume);
pub(crate) fn cobalt_app_on_suspend(will_resume: u32) {
    __cobalt_app_on_suspend(will_resume != 0)
}

// MODULE_EXPORT bool on_deep_link(string url);
pub(crate) fn cobalt_app_on_deep_link(payload_size: u32) -> u32 {
    #[repr(C)]
    struct Header_<'a> {
        url: Str<'a>,
    }
    const _: () = assert!(size_of::<Header_<'_>>() == 8 && align_of::<Header_<'_>>() == 4);
    // SAFETY: no other payload is alive. A call from the host takes its
    // payload once, and such calls do not nest (R7.15).
    let payload_ = unsafe { Payload::take(payload_size) };
    // SAFETY: `Header_` is the header of this export (R13.11).
    let header_ = unsafe { payload_.header::<Header_<'_>>() };
    let result_ = __cobalt_app_on_deep_link(header_.url.as_str());
    result_ as u32
}

/// Connects the exports of `app` to the app's implementation. The app
/// invokes it once, with the type that implements `CobaltAppExports`.
#[macro_export]
macro_rules! cobalt_app_exports {
    ($app:ty) => {
        const _: () = {
            #[unsafe(no_mangle)]
            fn __cobalt_app_on_suspend(will_resume_: bool) {
                <$app as $crate::app::CobaltAppExports>::cobalt_app_on_suspend(will_resume_)
            }
            // ...
        };
    };
}
```

**Callbacks**

- **R17.38** The struct of a callback type (R17.16) holds the callback's id, in a field that is visible in the binding crate only: `pub(crate) id: u32`. Its function `new` calls the glue function of the callback type (R17.29), which takes the closure as its parameter `f_`, and does this:
  - It wraps the closure in a function `run_`. The one parameter of `run_` is a tuple of the Wasm parameters that the callback type has after the id (13.3): `(payload_size,)` for a callback type with a payload, and `()` for one with no parameters. `run_` does the steps of an export's glue function (R17.36), with `f_` in the place of the app's function. `f_` ends in an underscore, as every name that the glue adds: `run_` binds the scalar parameters of the callback type by their IDL names, and one of them can be named `f`.
  - It registers `run_` in the registry of the callback type's signature (R17.41), which gives the id: `runtime_glue::CALLBACKS_<SIGNATURE>.register(run_)`.

  Dropping the struct takes the callback out of that registry (R17.17): the glue file implements `Drop` for the struct, as a call of `runtime_glue::CALLBACKS_<SIGNATURE>.unregister(self.id)`.
- **R17.39** A callback id is not 0 (R13.2), and no two callbacks that are in use have the same id, whatever their types (R13.3). An id that is not in use in the registry of a signature does nothing there (R13.8): that covers an id of another signature, and the id of a callback that was dropped. The binding never gives the id of a dropped callback to a later callback: such an id does nothing, for as long as the host keeps it (R16.22). The binding has 65,536 slots for callbacks. A callback that is in use takes one slot, and a slot that has held 65,535 callbacks is not used again. So at most 65,536 callbacks can be in use at once, less the slots that are not used again, and an instance can make at most 4,294,901,760 callbacks.

*Informative.* The support code makes an id from the index of a slot in one table, and the slot's generation, 16 bits each (`callbacks.rs`). The slot holds the callback's function, and the tag of the callback's registry (R17.41): an id finds a callback only in a slot that has the id's generation and the tag of the run function's registry. A slot is used again when its callback is dropped, with the next generation. After generation 65,535 there is no next one: the slot is retired. It is not used again, no id finds it, and it keeps its 8 bytes in the table. So the id of a dropped callback finds no callback from then on. That holds also if the app drops a callback that the host may still run, which R17.18 tells it not to do.

*Example.* `StatusCallback` of `player` has scalar parameters only and the signature `vii`, so `run_` binds them by their IDL names. From `cobalt/wasm/gen/guest/player_glue.rs`:
```rust
pub(crate) fn new_cobalt_player_status_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, CobaltPlayerState) + 'static,
) -> CobaltPlayerStatusCallback {
    let run_ = move |(player, state): (u32, u32)| f_(player, CobaltPlayerState(state));
    CobaltPlayerStatusCallback { id: runtime_glue::CALLBACKS_VII.register(run_) }
}

impl Drop for CobaltPlayerStatusCallback {
    fn drop(&mut self) {
        runtime_glue::CALLBACKS_VII.unregister(self.id);
    }
}
```
In the same file, `new_cobalt_player_error_callback` is the glue of `ErrorCallback`, which has a string: its `run_` takes `(payload_size,)`, does the steps of R17.36, and is registered in `CALLBACKS_VI`. In `system_glue.rs`, `new_cobalt_system_timer_callback` has `let run_ = move |()| f_();`, which is registered in `CALLBACKS_V`. A callback type with a result is `ReadyCallback` of `app` (10.2): in `app_glue.rs`, its `run_` returns `result_ as u32`, and its registry, `CALLBACKS_I`, is that of the run function `run_i`, which the `runtime` of 10.2 declares, and the one of the source tree does not.

**Indirect structs**

- **R17.40** The glue has no code for a struct or an enum. An indirect struct in a payload is the struct of the API (R17.10), as the host wrote it (R17.33): each of its strings and arrays is a `Str` or a `Slice` field, with the address and the count that the host wrote. That holds for a struct in the header, in another struct and in an array, and for a struct that another interface declares. `<interface>_glue.rs` names a struct only as the type of a parameter, or of a member of a header.

*Informative.* One struct serves in both directions: an import passes the app's struct at its own address (R17.30), and an export or a callback gets the struct in the payload, where the host wrote it. The C++ side has a second struct for a struct that the host sends (R16.9), because the host can't fill the guest's bytes with views of its own data: a host pointer has 64 bits, and an address of the guest 32.

*Example.* `SessionKeyStatusesChangedCallback` of `drm` has a parameter `ARRAY(KeyInfo) keys`, and a `KeyInfo` has an array of bytes, `key_id`. The header has the array as a `Slice` of the struct of the API, and the glue passes it on as a `&[CobaltDrmKeyInfo]`. Each `CobaltDrmKeyInfo` of it has its `key_id` as a `Slice<u8>`, which the host wrote (Example 2 of 13.3). From `cobalt/wasm/gen/guest/drm_glue.rs`:
```rust
pub(crate) fn new_cobalt_drm_session_key_statuses_changed_callback(
    mut f_: impl FnMut(CobaltRuntimeHandle, &[u8], &[CobaltDrmKeyInfo<'_>]) + 'static,
) -> CobaltDrmSessionKeyStatusesChangedCallback {
    let run_ = move |(payload_size,): (u32,)| {
        #[repr(C)]
        struct Header_<'a> {
            drm_system: CobaltRuntimeHandle,
            session_id: Slice<'a, u8>,
            keys: Slice<'a, CobaltDrmKeyInfo<'a>>,
        }
        const _: () = assert!(size_of::<Header_<'_>>() == 20 && align_of::<Header_<'_>>() == 4);
        // SAFETY: no other payload is alive. A call from the host takes its
        // payload once, and such calls do not nest (R7.15).
        let payload_ = unsafe { Payload::take(payload_size) };
        // SAFETY: `Header_` is the header of this callback type (R13.11).
        let header_ = unsafe { payload_.header::<Header_<'_>>() };
        f_(header_.drm_system, header_.session_id.as_slice(), header_.keys.as_slice())
    };
    CobaltDrmSessionKeyStatusesChangedCallback { id: runtime_glue::CALLBACKS_VI.register(run_) }
}
```
The struct itself is in `drm.rs`, and its layout check in `drm_raw.rs`.

**`runtime`**

- **R17.41** `runtime` has the same three files:
  - `runtime.rs` has the constants and types of the interface, and no function (R17.24).
  - `runtime_raw.rs` has the declaration of the Wasm import `take`, which only the support code calls, and the definition of each run function that `runtime` declares (R4.25), as a Wasm export (R17.26). For a struct or an enum that `runtime` declares (R4.26), it also has the layout checks that the raw file of any interface has (R17.27).
  - `runtime_glue.rs` has, for each run function `run_<signature>`, a registry of the callbacks of that signature, `pub(crate) static CALLBACKS_<SIGNATURE>: Registry<A, R>`, and the glue function of the run function. `A` is a tuple of the run function's parameters after the id, and `R` is its result, with the Rust types of R17.25; `R` is `()` if it has none. The registry is made with `unsafe { Registry::new(<tag>) }`. The tag is a number that no other registry has: 1 for the first run function that `runtime` declares, 2 for the second, and so on. The support code tells by the tag which signature a callback has, and so which type its closure has. The glue function is one call of the registry's `run`, with the id and a tuple of the other parameters. If the id is not in use for that signature, `run` does nothing and returns the zero value (R13.8, R17.39). For a callback type that `runtime` declares (R4.26), it also has what the glue file of any interface has (R17.28): the glue of the callback type.

*Example.* The registries of `runtime` (4.7) and the glue function of one run function, from `cobalt/wasm/gen/guest/runtime_glue.rs`:
```rust
// The callbacks in use, by signature (R13.5). The first type is a tuple of
// the run function's parameters after the id, and the second is its result.
// The number is the tag of the signature, which a slot of the table of
// callbacks holds (callbacks.rs).
// SAFETY: each registry has a tag of its own.
pub(crate) static CALLBACKS_V: Registry<(), ()> = unsafe { Registry::new(1) };
pub(crate) static CALLBACKS_VI: Registry<(u32,), ()> = unsafe { Registry::new(2) };
pub(crate) static CALLBACKS_VII: Registry<(u32, u32), ()> = unsafe { Registry::new(3) };
pub(crate) static CALLBACKS_VIII: Registry<(u32, u32, u32), ()> = unsafe { Registry::new(4) };

// The run functions (R13.6). An id that is not in use for the signature does
// nothing (R13.8).
pub(crate) fn cobalt_runtime_run_v(id: u32) {
    CALLBACKS_V.run(id, ())
}
```
`runtime_raw.rs` there declares `cobalt_runtime_take`, and defines the four Wasm exports, each as one call of its glue function, such as `runtime_glue::cobalt_runtime_run_v(id)`. `runtime.rs` has the constants of `runtime` and the alias `CobaltRuntimeHandle`. A run function with a result is `run_i`, which the `runtime` of 10.2 declares for `app`, and the one of the source tree does not. For it, `runtime_glue.rs` has a registry whose second type is `u32`, and a glue function that returns the result of `run`. Here `run_i` is declared after the other four, so its tag is 5:
```rust
pub(crate) static CALLBACKS_I: Registry<(), u32> = unsafe { Registry::new(5) };
// ...
pub(crate) fn cobalt_runtime_run_i(id: u32) -> u32 {
    CALLBACKS_I.run(id, ())
}
```

### 17.9 Panics
- **R17.42** A panic in guest code ends as a Wasm trap. During a call from the host, that is a fault (chapter 15).
- **R17.43** The binding panics in these cases: a `take` that returns 0; a payload that is smaller than its header (R17.34); a callback that is made when no slot is left for it (R17.39); and a call of a run function while a callback is running, which breaks R7.15. The binding checks the last case in every build, for a callback that is in use: for one that the guest has dropped, the call does nothing (R13.8). A binding with callbacks of more than 65,535 signatures, which needs a `MAX_CALLBACK_PARAMS` (R4.22) of 7 or more, does not compile: a tag is a `u16` (R17.41).

---

# Appendix A. Grammar

The grammar is in EBNF: `{ x }` is zero or more, `[ x ]` is optional, `|` separates alternatives, and quoted text is literal. White space and comments separate tokens and are otherwise ignored, except that an `#include` ends at the end of its line. White space is spaces, tabs and the ends of lines: a file has no other control character, in a comment or outside (R4.1). Chapters 4 to 8 give the rules the grammar doesn't express, such as which type may appear where.

```ebnf
file              = { include } interface { interface } ;

include           = "#include" string-literal end-of-line ;

interface         = "interface" lower-name "{" { declaration } "}" ;

declaration       = constant | enum | struct | typedef | callback-type | import | export ;

(* Constants *)
constant          = "const" const-type upper-name "=" constant-expr ";" ;
const-type        = "int32_t" | "uint32_t" | "int64_t" | "uint64_t" | "float" | "double" | "string"
                  | type-name ;      (* a typedef of an integer type or of a float type *)
constant-expr     = int-expr | float-expr | string-literal ;
int-expr          = shift-expr { "|" shift-expr } ;
shift-expr        = add-expr { "<<" add-expr } ;
add-expr          = mul-expr { ( "+" | "-" ) mul-expr } ;
mul-expr          = unary-expr { "*" unary-expr } ;
unary-expr        = [ "-" ] primary ;
primary           = int-literal | name-ref | "(" int-expr ")" ;
float-expr        = float-term { ( "+" | "-" ) float-term } ;
float-term        = float-unary { "*" float-unary } ;
float-unary       = [ "-" ] float-primary ;
float-primary     = number | constant-ref | "(" float-expr ")" ;

(* Type declarations *)
enum              = "enum" camel-name "{" enumerator { "," enumerator } [ "," ] "}" ";" ;
enumerator        = upper-name "=" int-expr ;

struct            = "struct" camel-name "{" field { field } "}" ";" ;
field             = type lower-name ";" ;

typedef           = "typedef" type camel-name ";" ;

callback-type     = "typedef" result camel-name "(" parameters ")" ";" ;

(* Functions *)
import            = "MODULE_IMPORT" result lower-name "(" import-parameters ")" ";" ;
export            = "MODULE_EXPORT" result lower-name "(" parameters ")" ";" ;

result            = "void" | type ;
parameters        = [ parameter { "," parameter } ] ;
parameter         = type lower-name ;
import-parameters = [ import-parameter { "," import-parameter } ] ;
import-parameter  = type [ "*" ] lower-name ;

(* Type references *)
type              = "int32_t" | "uint32_t" | "int64_t" | "uint64_t" | "float" | "double"
                  | "bool" | "string" | array-type | optional-type | type-name ;
type-name         = [ lower-name "::" ] camel-name ;
array-type        = "ARRAY" "(" element-type [ "," int-expr ] ")" ;
element-type      = "uint8_t" | type ;
optional-type     = "OPTIONAL" "(" type ")" ;

(* References to constants and enumerators *)
constant-ref      = [ lower-name "::" ] upper-name ;
name-ref          = [ lower-name "::" ] [ camel-name "::" ] upper-name ;

(* Tokens *)
lower-name        = lower-letter { lower-letter | digit } { "_" ( lower-letter | digit ) { lower-letter | digit } } ;
upper-name        = upper-letter { upper-letter | digit } { "_" ( upper-letter | digit ) { upper-letter | digit } } ;
camel-name        = camel-word { camel-word } ;
camel-word        = upper-letter ( lower-letter | digit ) { lower-letter | digit } ;
int-literal       = decimal ;
decimal           = "0" | nonzero-digit { digit } ;
number            = decimal [ "." digit { digit } ] ;
string-literal    = '"' { string-char } '"' ;
comment           = "//" { comment-char } ;

lower-letter      = "a" | … | "z" ;
upper-letter      = "A" | … | "Z" ;
digit             = "0" | … | "9" ;
nonzero-digit     = "1" | … | "9" ;
string-char       = any printable ASCII character except '"' and "\" ;
comment-char      = a tab, or any character that is not a control character ;
```

After `typedef` come a type, or `void`, and a name. If `(` follows the name, the declaration is a callback type. If `;` follows, it is a typedef.

A constant's declared type decides how its expression is read: as an integer constant expression, a float constant expression or a string literal.

Chapter 5 says what a name refers to. In brief:

| Written | Refers to |
|---|---|
| `Handle` | a type of the current interface, or else of `runtime` |
| `media::AudioStreamInfo` | a type of the interface `media` |
| `KEY_ID_MAX_SIZE` | a constant of the current interface, or else of `runtime`. Inside an enum, it can also be an earlier enumerator of that enum. |
| `drm::KEY_ID_MAX_SIZE` | a constant of the interface `drm` |
| `State::PRESENTING` | an enumerator of the enum `State`, which is in the current interface or else in `runtime` |
| `player::State::PRESENTING` | an enumerator of the enum `State` in the interface `player` |

In `X::NAME`, the form of `X` tells what it is: a CamelCase name is an enum, of the current interface or else of `runtime`, and a lower-case name is an interface.
