# Cobalt Wasm IDL: Generators

This document defines the two tools that write the generated code of the Cobalt Wasm IDL: the *IDL generator* and the *engine generator for V8*. It is for those who build Cobalt and its guest, and for those who change the tools. Host code and app code never deal with it.

| Part | Content |
|---|---|
| I. Overview | the two generators, and what each reads and writes |
| II. The IDL generator | how it is run, what it checks, and what it writes |
| III. The engine generator for V8 | how it is run, and what it writes |
| IV. Generator Tests | how the tools are tested |

The two generators exist as working scripts, `widl_gen.py` and `v8_binding_gen.py`, each in a folder of its own under `cobalt/wasm/tools/`. Every example of generated code in this document is output of these scripts: a part of a file that is checked in under `cobalt/wasm/gen/`, unless the example says otherwise.

# Part I. Overview

## 1. The generators

```mermaid
flowchart LR
    idl["IDL files (.widl)"]

    subgraph widl_gen["widl_gen.py: the IDL generator"]
        front["front end: read, parse, check, lay out"]
        host_emitter["emitter: C++ host binding"]
        guest_emitter["emitter: Rust guest binding"]
        description_emitter["emitter: binding description"]
        front --> host_emitter
        front --> guest_emitter
        front --> description_emitter
    end

    host_files["#lt;interface#gt;_host.h, _raw.h, _glue.cc, sources.gni"]
    guest_files["#lt;interface#gt;.rs, _raw.rs, _glue.rs, lib.rs"]
    description["binding_description.json"]

    subgraph v8_gen["v8_binding_gen.py: the engine generator for V8"]
        v8_reader["reader: read and check the binding description"]
        v8_emitter["emitter: engine binding for V8"]
        v8_reader --> v8_emitter
    end

    v8_files["v8_binding_table.h, v8_import_binding.cc, v8_export_binding.cc, sources.gni"]

    idl --> front
    host_emitter --> host_files
    guest_emitter --> guest_files
    description_emitter --> description
    description --> v8_reader
    v8_emitter --> v8_files
```

- **G1.1** There are two generators:

| Generator | Reads | Writes |
|---|---|---|
| the *IDL generator*, `widl_gen.py` | the IDL files | the host binding (Part IV of the specification), the guest binding (Part V) and the binding description (chapter 3 of the engine binding document) |
| the *engine generator for V8*, `v8_binding_gen.py` | the binding description | the engine binding for V8 (chapters 5 and 6 of the engine binding document) |

Another engine gets an engine generator of its own, and nothing else changes.

- **G1.2** The two programs share no code. An engine generator reads the binding description and no IDL file (E3.2): the description is the whole contract between the two.
- **G1.3** Both are Python 3 scripts that use the standard library only. They need no build step and no package, so the same scripts run by hand, from another script, and from a step of a build.
- **G1.4** The IDL generator has no file format of its own between its front end and its emitters. A run that writes only some of the outputs reads and checks all the IDL files again (G4.1). So one run can write every output, and a run can also write the host binding alone, or the guest binding alone.
- **G1.5** A generator lays its output out with the formatter of the language: `clang-format` for C++ and `rustfmt` for Rust (G6.4). The generator itself only breaks lines of comments.

## 2. Terms

This document uses the terms of the specification and of the engine binding document. It adds these:

| Term | Meaning |
|---|---|
| specification | the Cobalt Wasm IDL specification, `cobalt_wasm_idl_spec.md`. Its rules have names that start with `R`, such as R4.1. |
| engine binding document | "Cobalt Wasm IDL: Engine Binding", `cobalt_wasm_idl_engine_binding.md`. Its rules have names that start with `E`, such as E3.1. |
| run | one execution of a generator |
| front end | the part of the IDL generator that reads, parses and checks the IDL files, and works out every layout number |
| emitter | a part of the IDL generator that writes one kind of output from what the front end has worked out |
| include root | the directory that the paths of `#include` lines are relative to (G4.3) |
| source tree | the Cobalt source tree. Its *root* is the directory that has `cobalt/` in it. |
| diagnostic | an error or a warning that a generator reports (5.3) |
| echo | the comment above a piece of generated code that repeats the IDL declaration it is generated from (G6.7) |

# Part II. The IDL generator

## 3. The command line of `widl_gen.py`

```
widl_gen.py [options] FILE.widl ...
```

- **G3.1** The options are:

| Option | Meaning | Default |
|---|---|---|
| `--include-root=DIR` | the include root (G4.3) | `.` |
| `--host-out-dir=DIR` | writes the C++ host binding to `DIR` | not written |
| `--guest-out-dir=DIR` | writes the Rust guest binding to `DIR` | not written |
| `--description-out=FILE` | writes the binding description to `FILE` | not written |
| `--sources-gni-out=FILE` | writes the list of the generated C++ files to `FILE`, for a `BUILD.gn` file (G7.6) | not written |
| `--gen-include-dir=DIR` | the directory of the generated C++ files, as an `#include` line has it: a path from the root of the source tree (G7.1, G7.6) | `cobalt/wasm/gen/host` |
| `--core-include-dir=DIR` | the directory of the C++ support code, as an `#include` line has it: a path from the root of the source tree | `cobalt/wasm/host/core` |
| `--rust-support-modules=a,b,...` | the modules of the Rust support code, which `lib.rs` declares (G8.2) | `callbacks,payload,wire` |
| `--rust-support-dir=PATH` | the directory of the Rust support files, as a path from the directory of `lib.rs`, such as `../../guest` (G8.2) | the directory of `lib.rs` |
| `--clang-format=PATH`, `--clang-format-style=STYLE` | the `clang-format` to run on the C++ files, and its `--style` | not laid out; `Chromium` |
| `--rustfmt=PATH`, `--rustfmt-config=FILE` | the `rustfmt` to run on the Rust files, and its `rustfmt.toml` | not laid out; none |
| `--werror` | a warning fails the run | off |

- **G3.2** With no output option, a run only checks the IDL files.
- **G3.3** The exit status is 0 if the IDL files keep every rule and what the options ask for is written. It is 1 if an IDL file breaks a rule, can't be read, or, with `--werror`, has a warning: nothing is written then. It is 2 if the generator can't run: an option is wrong, a formatter fails, or a file can't be written.
- **G3.4** A run writes all of its files or none (G6.1). It writes nothing else: no log, and nothing outside the directories that the options name. Diagnostics go to the standard error stream.

*Example.* A run that writes every output for the IDL files of the source tree, laid out, from the root of the source tree. The formatters are those of the source tree, for Linux:

```
python3 cobalt/wasm/tools/widl/widl_gen.py \
    --include-root=. \
    --host-out-dir=cobalt/wasm/gen/host \
    --description-out=cobalt/wasm/gen/host/binding_description.json \
    --sources-gni-out=cobalt/wasm/gen/host/sources.gni \
    --guest-out-dir=cobalt/wasm/gen/guest --rust-support-dir=../../guest \
    --clang-format=buildtools/linux64-format/clang-format \
    --clang-format-style=file:.clang-format \
    --rustfmt=third_party/rust-toolchain/bin/rustfmt \
    --rustfmt-config=.rustfmt.toml \
    cobalt/wasm/idl/buffer_store.widl cobalt/wasm/idl/drm.widl \
    cobalt/wasm/idl/media.widl cobalt/wasm/idl/player.widl \
    cobalt/wasm/idl/runtime.widl cobalt/wasm/idl/system.widl
```

`cobalt/wasm/tools/regen.py` makes this run for every `*.widl` file of `cobalt/wasm/idl/`, with the files sorted by name, and then the run of the engine generator (chapter 10) on the binding description, with `--out-dir=cobalt/wasm/gen/v8`, `--sources-gni-out=cobalt/wasm/gen/v8/sources.gni` and the same two options for `clang-format`. It has the two generators write into a temporary directory, and puts the files in place when both runs have succeeded: the files are the same as those that the two runs write in place.

And a run by hand that only checks the IDL files (G3.2):

```
python3 cobalt/wasm/tools/widl/widl_gen.py --include-root=. cobalt/wasm/idl/*.widl
```

## 4. The IDL files of a run

- **G4.1** The IDL files of a run are its arguments. A run is given all the IDL files, whatever it writes: the checks across interfaces, `lib.rs` and the binding description need them all.
- **G4.2** A file that is given twice is read once.
- **G4.3** The path of an `#include` line is relative to the *include root*, not to the directory of the file that has the line. With the root of the source tree as the include root, an include is `#include "cobalt/wasm/idl/runtime.widl"` in every file.
- **G4.4** An included file MUST be one of the files of the run: the generator reads no file that it was not given. An include of any other file is an error.
- **G4.5** *The order of the IDL files.* The generator processes the files in the order in which they are given, but each file after the files that it includes. The interfaces of a file are in the order in which the file declares them. This order is *the order of the IDL files*: it is the order of the interfaces in the binding description (E3.1). The order in which the files are given does not change what the generated code does.

## 5. Checking

### 5.1 What is checked

- **G5.1** The IDL generator checks every rule of Parts II and III of the specification that an IDL file can break: chapters 4 to 8, and the rules of chapter 13 on signatures. It checks them before it writes anything. The tests have at least one failing input for each of these rules (13.2).
- **G5.2** The front end works in these steps:

| Step | What it does | On an error |
|---|---|---|
| 1. read and parse | reads each file, in the order in which the files are given, and builds its declarations by the grammar (Appendix A of the specification); keeps the comments (G6.6) | a file that can't be used is reported, and the run stops after the last file; a syntax error stops the run at once (G5.3) |
| 2. order | resolves the includes, and puts the files in order (G4.4, G4.5) | reported; then the run stops |
| 3. resolve | for each declaration, in order: resolves its names, computes its constant expressions, checks the rules on it, and works out its layout and its Wasm types | the declaration is given up (G5.4) |
| 4. whole set | checks what needs every interface: `runtime` (4.7 of the specification), the signatures of the callback types, and the generated names | reported |

A file *can't be used* if its name does not end in `.widl`, if it can't be read, or if it is not UTF-8 text (R4.1).

- **G5.3** A *syntax error* stops the run: only the first one is reported. A token that the IDL does not have, such as `/*`, `#define` or `[`, is a syntax error.
- **G5.4** A declaration that breaks any other rule gets one error, for the first rule that it breaks, and is *given up*: the run goes on with the next declaration. A declaration that uses one that was given up is given up too, with no message.
- **G5.5** A rule that the specification states with SHOULD gives a *warning*, not an error: R4.12 and R6.43. `--werror` makes a warning fail the run.

### 5.2 Rules that this document adds

- **G5.6** In the value of an enumerator, a name with no `::` is an earlier enumerator of the same enum, if the enum has one of that name (R5.12). Otherwise it is a constant. So an enumerator hides a constant of the same name.
- **G5.7** The generator accepts 64 levels of parentheses, of `ARRAY(…)` and of `OPTIONAL(…)` inside one another, counted together. More is a syntax error.

### 5.3 Diagnostics

- **G5.8** A diagnostic has the form that compilers use, so that an editor can jump to the place:

  ```
  <file>:<line>:<column>: <error or warning>: [<rule>] <text>
  <line number> | <the line of the IDL file>
                | <a caret under the place>
  ```

  - `<file>` is the path as it was given to the generator.
  - `<rule>` is the rule that the file breaks: one of the specification, or one of this document, such as `G5.7`. A message that no rule is about has no `[<rule>]`.
  - A diagnostic that is not about a place in a file starts with `widl_gen:` and has no line of a file under it: `widl_gen: error: can't read 'cobalt/wasm/idl/speaker.widl': No such file or directory`.

*Example.* One run on a file with four broken declarations, whose name is not that of its interface. The file is made up for this example, and so are the files of the next two: the source tree has no `tuner.widl`, `amplifier.widl` or `mixer.widl`.

```
cobalt/wasm/idl/tuner.widl:8:3: error: [R6.31] the type of a field is a scalar type, string, an array type or a struct; not a callback type or void
    8 |   TuneCallback on_tune;
      |   ^~~~~~~~~~~~
cobalt/wasm/idl/tuner.widl:13:10: error: [R6.8] two enumerators of one enum can't have the same value: 'IDLE' is 0 too
   13 |   BUSY = 0,
      |          ^
cobalt/wasm/idl/tuner.widl:16:15: error: [R7.2] a result is void or a scalar type: an integer type, a float type, bool or an enum
   16 | MODULE_IMPORT string get_name(uint32_t station);
      |               ^~~~~~
cobalt/wasm/idl/tuner.widl:17:63: error: [R5.18] the C++ glue of 'set_labels' would have two variables named 'result_': one for 'result', and one of its own
   17 | MODULE_IMPORT bool set_labels(ARRAY(string) labels, uint32_t* result);
      |                                                               ^~~~~~
cobalt/wasm/idl/tuner.widl:3:11: warning: [R4.12] 'cobalt/wasm/idl/tuner.widl' declares 'radio': a file should contain one interface, and have its name
    3 | interface radio {
      |           ^~~~~
```

A syntax error, which stops the run:

```
cobalt/wasm/idl/amplifier.widl:5:3: error: [R6.32] expected ';' after a field, found 'double'
    5 |   double volume;
      |   ^~~~~~
```

An include of a file that the generator was not given:

```
cobalt/wasm/idl/mixer.widl:2:10: error: 'cobalt/wasm/idl/drm.widl' is included, but is not in the list of IDL files given to the generator
    2 | #include "cobalt/wasm/idl/drm.widl"
      |          ^~~~~~~~~~~~~~~~~~~~~~~~~~
```

## 6. All generated files

- **G6.1** *All or nothing.* The generator makes every output of a run, laid out, before it writes the first file. If anything fails, it writes nothing.
- **G6.2** *Deterministic.* Two runs with the same input give the same bytes. The output depends only on the IDL files, on the options, on the order in which the files are given (G4.5) and on the version of the formatter. It has no date, no path of the machine and no name of a user.
- **G6.3** *Files.* A generated file is UTF-8 text with `\n` line ends. R16.1 and R17.1 say which files are written.
- **G6.4** *Layout.* The generator runs the formatter of the language on its output: `clang-format` on the C++ files, with the `.clang-format` of the Chromium tree, and `rustfmt` on the Rust files, with the `.rustfmt.toml` of the Chromium tree and the 2021 edition (R17.7), which the generator gives `rustfmt` itself. The caller names the formatters with options (G3.1). A laid-out file is one that its formatter leaves as it is, so a checked-in generated file passes the format check of the tree. A run without the formatter options leaves the code as the emitters write it, one statement on each line: it compiles, and is not meant to be read.
- **G6.5** *The first comments.* Every generated file but the binding description starts with the copyright header of the hand-written files of `cobalt/`, as comments, and then a blank line: `Copyright 2026 The Cobalt Authors. All Rights Reserved.` and the notice of the Apache License 2.0. The header is fixed text of the generator, year included, and there is no option for it. After the header:

  | File | Has |
  |---|---|
  | a C++ or Rust file of the IDL generator | one comment: which IDL file it is generated from, what the file is, in C++ "Do not edit", and how the file is changed. In Rust it is a `//!` comment. |
  | a C++ file of the engine generator | two comments. The first: that the engine generator for V8 has generated the file from the binding description, "Do not edit", and how the file is changed. The second: what the file is. |
  | `sources.gni`, of either generator | one `#` comment: what the file is, "Do not edit", and how the file is changed |
  | the binding description | no header and no comment: JSON has none |

  *How the file is changed* is the last paragraph of its comment: `To change this file, change the IDL file and run cobalt/wasm/tools/regen.py.` A file that is generated from all the IDL files, which `lib.rs`, `sources.gni` and the files of the engine generator are, has `the IDL files` there.

  The start of `cobalt/wasm/gen/host/system_host.h`:

  ```cpp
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

  // Generated from system.widl. The host API of the interface `system`: its
  // constants and types, and the functions that host code implements (imports)
  // and calls (exports). Do not edit.
  //
  // To change this file, change the IDL file and run
  // cobalt/wasm/tools/regen.py.

  #ifndef COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
  #define COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_
  ```
- **G6.6** *Comments of the IDL files.* The generator carries these comments into the files that people read, `<interface>_host.h` and `<interface>.rs`, as `//` comments with the text unchanged:

  | Comment in the IDL file | Goes |
  |---|---|
  | the `//` lines right above a declaration, an enumerator or a field, with no blank line between | above what is generated for it |
  | a `//` comment after a constant, a typedef, an enumerator or a field, on the same line | after what is generated for it, on the same line |
  | the `//` lines right above `interface` | in `<interface>_host.h`, into the first comment of the file, before its last paragraph (G6.5); in `<interface>.rs`, into a `//` comment of its own, after the `//!` comment |
  | any other comment: at the start of a file, between declarations with blank lines around it, inside a parameter list | nowhere |

  A name of the IDL in a comment stays as it is written: `TICKET_INVALID`, not `COBALT_DRM_TICKET_INVALID`. Only the formatter breaks a comment line, if it is too long for the file. A comment above a typedef of a variable-length array goes nowhere: that typedef has no generated type (R16.9, R17.8). Of two fields or enumerators that are written on one line, both get the comment lines above that line, and only the last one gets the comment after it.
- **G6.7** *Echoes.* Above the code for an import, an export or a callback type, a generated file has the declaration as a comment: the *echo*. It is the declaration on one line, with single spaces. An echo that is longer than 80 columns is broken, so that a formatter leaves it as it is:

  1. after commas of the parameter list, with the next lines under the first parameter;
  2. if a parameter does not fit there, with the parameter list on the next line, four columns in;
  3. if a parameter does not fit there either, between words, wherever a parameter ends.

  The files with echoes are `<interface>_host.h`, `<interface>_glue.cc`, `<interface>.rs` and `<interface>_glue.rs`. The raw files, `_raw.h` and `_raw.rs`, have no echoes and none of the comments of G6.6. The functions of `runtime` have no echoes either.

  *Example.* From `cobalt/wasm/gen/host/system_host.h`, an echo of one line, and one that is broken under the first parameter:

  ```cpp
  // typedef void TimerCallback();
  // ...
  // MODULE_IMPORT Handle set_timer(uint32_t delay_ms, bool repeat,
  //                                TimerCallback callback);
  ```

## 7. The C++ files

Chapter 16 of the specification defines the content of the three C++ files of an interface. This chapter adds what a generator has to decide beyond it.

- **G7.1** *The frame of a file.* A header has an include guard that is made from its path: `COBALT_WASM_GEN_HOST_SYSTEM_HOST_H_` for `cobalt/wasm/gen/host/system_host.h`. A file with no content, such as the raw header and the glue file of an interface that has constants only, is its first comments (G6.5) and nothing else.

  A file includes what its own text uses, and nothing else: the standard header or the `base/` header of each name that it uses, and:

  | Used in the file | Include |
  |---|---|
  | `WasmEnv`, `WasmEnvPtr` | `wasm_env.h` of the support code |
  | `PayloadWriter`, `PayloadAlign` | `payload.h` of the support code |
  | `guest::string_view`, `guest::span`, `guest::optional`, or a `guest::` struct that the file declares | `guest.h` of the support code |
  | a generated type of another interface | that interface's `_host.h` |

  A glue file also includes the `_host.h` and the `_raw.h` of its own interface, and `runtime_raw.h` if it runs a callback. It does not repeat the includes that these headers have, and it gets `UNSAFE_BUFFERS` through `wasm_env.h`.
- **G7.2** *The order in `<interface>_host.h`:* the constants, types and callback types, in the order of the IDL file; then the imports; then the exports. Each enum is followed by its `IsValid`, and each plain struct that holds an enum, at any depth, by its layout checks and then its `IsValid` (R16.9). An indirect struct is the struct that host code fills (R16.9), and then its `guest::` struct with its layout checks (R16.31), in a `namespace guest { … }` of its own. The comments of the IDL file are on the first struct of the two: the `guest::` struct has one line of its own instead, ``// `S` as it is in the guest's memory and in a payload.``, and no comments on its fields. Constants that follow one another are written with no blank line between them, and so are type aliases, unless one has a comment of its own.
- **G7.3** *The order in `<interface>_raw.h`:* in the namespace `cobalt::wasm::raw`, the imports and then the exports.
- **G7.4** *The order in `<interface>_glue.cc`:* in an unnamed namespace, `DataSize` and `WriteStruct` of each indirect struct that an export or a callback passes (R16.41), then the functions that callbacks run (R16.39), each group in the order in which the IDL files declare the types, then what each export with a payload has (R16.37), in the order of the exports; then, in the namespace `raw`, the raw functions of the imports; then the functions of the exports. A callback type or an export with a payload has, in this order, the struct of its parameters, the header struct with its check, `PayloadSize` and `WriteParams`; for a callback type they come right before its function. A glue file has the functions of the unnamed namespace also for an indirect struct or a callback type that another interface declares.
- **G7.5** *Constants.* A constant is written as the value that the front end has computed, not as its expression (R6.19):

  | Type | C++ | Rust |
  |---|---|---|
  | an integer type | the decimal number. A value above 2⁶³ − 1 has the suffix `u`. −2⁶³ is written `(-9223372036854775807 - 1)`, because C++ has no literal for it. | the decimal number |
  | `double` | the shortest decimal text that gives the value back, with a `.` or an exponent in it: `0.25`, `1.0`, `1e+17` | the same text |
  | `float` | the shortest decimal text that gives the `float` back, with the suffix `f`: `0.1f` | the same text, without the suffix |
  | `string` | the literal, in double quotes | the same |

- **G7.6** *The list of the files.* With `--sources-gni-out=FILE`, the generator writes a GN file with one list: every generated C++ file of the run, sorted by name, each as `//`, the directory of `--gen-include-dir`, and the name of the file. The list is named after that directory: in lower case, with one `_` for every run of other characters than letters and digits, without a `_` at its end, and then `_sources`. With the default it is `cobalt_wasm_gen_host_sources`. The file starts with the comments of G6.5, and is written as `gn format` leaves it. The option does not need `--host-out-dir`.

  The directory of `--gen-include-dir` MUST be a path from the root of the source tree, so that it is valid in GN, in an `#include` line and in an include guard. Its parts have letters, digits, `_`, `-` and `.` only; the first part starts with a letter, and every other part with a letter, a digit or `_`. A `/` at its end is dropped. The generator refuses another value, and the same holds for `--core-include-dir` and for the options of this kind of the engine generator (G10.1).

*Example.* `cobalt/wasm/gen/host/sources.gni` is this file for the IDL files of the source tree: its list, `cobalt_wasm_gen_host_sources`, has 17 files.

*Example (informative).* No interface of the source tree has an array of arrays. This is what the generator writes, with the formatter of the source tree, for an array of arrays of strings of the test interface `zoo` (`cobalt/wasm/tools/widl/testdata/zoo/zoo.widl`, 13.2): `MODULE_IMPORT void set_names(Names names, NameLists groups, ...)`, where `NameLists` is `ARRAY(ARRAY(string))`. The part of its raw function for `groups` is one check, of the outer array (R16.35). Host code reads the inner arrays, and each is checked then (R16.36):

```cpp
const base::span<const guest::span<const guest::string_view>> groups_ =
    env.GuestArray<const guest::span<const guest::string_view>>(groups,
                                                                groups_count);
```

And the same type in an export, `on_names`. R16.38 names the variables, at every depth. In `PayloadSize` for the parameters of `on_names`, what `groups` adds to the payload size:

```cpp
size_ += PayloadAlign(value.groups.size() *
                      sizeof(guest::span<const guest::string_view>));
for (const auto& e0_ : value.groups) {
  size_ += PayloadAlign(e0_.size() * sizeof(guest::string_view));
  for (const auto& e1_ : e0_) {
    size_ += PayloadAlign(e1_.size());
  }
}
```

And in `WriteParams`, how `groups` is written:

```cpp
const uint32_t groups_ = writer.Reserve(
    value.groups.size() * sizeof(guest::span<const guest::string_view>));
for (uint32_t i0_ = 0; i0_ < value.groups.size(); ++i0_) {
  const uint32_t groups1_ =
      writer.Reserve(value.groups[i0_].size() * sizeof(guest::string_view));
  for (uint32_t i1_ = 0; i1_ < value.groups[i0_].size(); ++i1_) {
    writer.Write(groups1_ + i1_ * uint32_t{sizeof(guest::string_view)},
                 guest::string_view{
                     writer.AppendString(value.groups[i0_][i1_]),
                     static_cast<uint32_t>(value.groups[i0_][i1_].size())});
  }
  writer.Write(
      groups_ + i0_ * uint32_t{sizeof(guest::span<const guest::string_view>)},
      guest::span<const guest::string_view>{
          groups1_, static_cast<uint32_t>(value.groups[i0_].size())});
}
header_.groups = {groups_, static_cast<uint32_t>(value.groups.size())};
```

## 8. The Rust files

Chapter 17 of the specification defines the content of the Rust files. This chapter adds what a generator has to decide beyond it.

- **G8.1** *`use` lines.* A generated file has a `use` line for each thing of another file that it uses, and for nothing else (R17.3). The lines for `core` come first, then those for the crate, each group sorted by path, with the names of one module in one line, in the order of rustfmt: a function or a macro, then a type, then a constant.
- **G8.2** *`lib.rs`.* `lib.rs` declares the modules of the support code, which the option `--rust-support-modules` names (R5.19), in the order of their names, each with `#[allow(dead_code)]`. Then it declares the three modules of each interface that has declarations, in the order of the interfaces' names (R17.2).

  The support files are in the directory of `lib.rs`, or, with `--rust-support-dir=PATH`, in another one: the declaration of each support module then also has `#[path = "PATH/<module>.rs"]`. `PATH` is a path from the directory of `lib.rs`, with `/` between its parts; a `/` at its end is dropped. The generator refuses a `PATH` that is empty, that starts with `/`, or that has a `"`, a `\`, or a character that is not printable.

  With `--rust-support-dir=../../guest`, as for the source tree, the support code of `cobalt/wasm/gen/guest/lib.rs` starts like this:

  ```rust
  // Support code. App code can't use it (R17.6). The interfaces of a build need
  // not use all of it.
  #[allow(dead_code)]
  #[path = "../../guest/callbacks.rs"]
  mod callbacks;
  #[allow(dead_code)]
  #[path = "../../guest/payload.rs"]
  mod payload;
  ```
- **G8.3** *The order in `<interface>.rs`:* as in the C++ header (G7.2): the constants and types in the order of the IDL file, the imports, and then the trait of the exports with the `pub use` of the macro.
- **G8.4** *The order in `<interface>_raw.rs`:* the layout checks of the structs, the checks of the types that an `OPTIONAL` names (R17.27), the checks of the enums, the block of the Wasm imports, and the Wasm exports.
- **G8.5** *The order in `<interface>_glue.rs`:* the callback types, the imports, and then the exports: the declarations of the app's functions, the glue functions, and the macro. In `runtime_glue.rs`, the registries and the glue functions of the run functions (R17.41) come before the callback types.

## 9. The binding description

Chapter 3 of the engine binding document defines the binding description: its members and its `version`. This chapter adds what the IDL generator decides beyond it.

- **G9.1** *The version.* The IDL generator writes `"version": 1` (E3.1). The number goes up with a change of the format that an engine generator has to know about.
- **G9.2** *`raw_header`.* It is `<interface>_raw.h` in the directory of `--gen-include-dir`: `cobalt/wasm/gen/host/<interface>_raw.h` with the default.
- **G9.3** *Layout.* Each import and each export is on a line of its own, so that a change of one function is a change of one line.

*Example.* The start of `cobalt/wasm/gen/host/binding_description.json`. Its interfaces are in the order of the IDL files (G4.5): `runtime`, `buffer_store`, `drm`, `media`, `player`, `system`.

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
        {"name": "cobalt_runtime_abi_version", "raw_function": "cobalt_runtime_abi_version", "params": [], "results": ["i32"], "raw_params": []},
        {"name": "cobalt_runtime_run_v", "raw_function": "cobalt_runtime_run_v", "params": ["i32"], "results": [], "raw_params": ["id"]},
        ...
```

# Part III. The engine generator for V8

## 10. The command line of `v8_binding_gen.py`

```
v8_binding_gen.py --description=FILE --out-dir=DIR [options]
```

- **G10.1** The options are:

| Option | Meaning | Default |
|---|---|---|
| `--description=FILE` | the binding description to read | required |
| `--out-dir=DIR` | where the three files are written | required |
| `--sources-gni-out=FILE` | writes the list of the three files to `FILE`, for a `BUILD.gn` file (G12.6) | not written |
| `--gen-include-dir=DIR` | the directory of these three files, as an `#include` line has it: a path from the root of the source tree, as G7.6 says for the IDL generator | `cobalt/wasm/gen/v8` |
| `--engine-include-dir=DIR` | the directory of the engine layer for V8, in the same form | `cobalt/wasm/v8` |
| `--core-include-dir=DIR` | the directory of the C++ support code, in the same form | `cobalt/wasm/host/core` |
| `--clang-format=PATH`, `--clang-format-style=STYLE` | as for the IDL generator (G3.1) | not laid out; `Chromium` |

- **G10.2** The exit status is 0 if the files are written. It is 1 if the generator does not understand the binding description (chapter 11): nothing is written then. It is 2 if the generator can't run: an option is wrong, the formatter fails, or a file can't be written. G6.1 to G6.5 hold for the engine generator too: its output is all or nothing, deterministic and laid out by `clang-format`, and its files start with the comments of G6.5.

## 11. Reading the binding description

- **G11.1** The generator refuses a binding description that it does not understand in full (E3.2), with a message that names the place, such as `interfaces[1].imports[0].params`. G11.2 to G11.5 say what it refuses.
- **G11.2** *The file.* The generator refuses:
  - a file that can't be read or is not JSON;
  - a `version` that is missing or is not the number 1 (G9.1);
  - an object with a member that E3.1 does not have, or without one that it has.
- **G11.3** *Names.* The generator refuses:
  - a name that is not a lower-case name (R5.1): the name of an interface, a Wasm name, the name of a raw function, or the name of a raw parameter. No such name ends in an underscore, so none clashes with a name that the generator adds (E3.3);
  - a name that the generator writes into C++ as an identifier, and that is a C++ keyword or a name that the generated functions use themselves: `env`, `uint32_t`, `uint64_t`, and the names that R5.15 lists after the keywords, `size_t` to `unix`. Such identifiers are the Wasm name of an export, which is an enumerator of `V8Export`, the name of a raw function, and the name of a raw parameter. The name of an interface and the Wasm name of an import are in strings and in comments only: an import named `delete` is accepted, as the IDL accepts it.
- **G11.4** *Interfaces.* The generator refuses:
  - two interfaces with the same `name`;
  - a `namespace` that is not `cobalt_` and the name of its interface (R12.1);
  - a `raw_header` that is not the path of a `.h` file under an include directory: its parts, with one `/` between two of them, have letters, digits, `_`, `-` and `.` only, and none starts with a `.`. Every `raw_header` that the IDL generator writes is such a path (G7.6, G9.2).
- **G11.5** *Functions.* The generator refuses:
  - a Wasm type other than `i32`, `i64`, `f32` and `f64`, in `params` or in `results`, or more than one result;
  - `raw_params` with another number of names than `params` has types, or two parameters of one function with the same name;
  - a raw function whose name does not start with the `namespace` of its interface and `_` (R16.27): this keeps out names that C++ has taken in other ways, such as the macro `offsetof`;
  - two imports with the same Wasm name in one namespace, two exports with the same Wasm name, or two functions with the same raw function.

## 12. The engine binding files

Part III of the engine binding document shows the three files of the engine binding for V8, as informative text. For the engine generator they are normative: it writes these files, in this form.

- **G12.1** *The binding table.* `v8_binding_table.h` has `V8Import`, the declaration of `GetV8Imports()`, the `enum class V8Export`, and `kV8ExportNames`. `V8Export` has one enumerator for each export, named as the export's Wasm name, in the order of the binding description. For a description with no export, `kV8ExportNames` is a `std::array<const char*, 0>`.
- **G12.2** *The import binding.* `v8_import_binding.cc` has two functions for each import: one in the namespace `fast` and one in the namespace `slow`, each with the name of the import's raw function. Both do the steps of E5.2. All fast functions come first, and then all slow ones, each group in the order of the binding description. Then comes the definition of `GetV8Imports()`, with one row for each import.
- **G12.3** *The export binding.* `v8_export_binding.cc` has the definition of each raw export function, in the order of the binding description. Each does the steps of E6.2 with `V8WasmEnv::ExportCall`.
- **G12.4** *Includes.* Each of the three files includes these headers, and no other:

| File | Includes |
|---|---|
| `v8_binding_table.h` | `<stddef.h>`, `<array>`, `base/containers/span.h`, `v8/include/v8-fast-api-calls.h`, `v8/include/v8-function-callback.h` |
| `v8_import_binding.cc` | `<stdint.h>`; then, in one block: the raw header of every interface that has an import, the binding table, `wasm_env.h`, `v8_wasm_values.h`, `v8/include/v8-context.h`, `v8/include/v8-fast-api-calls.h`, `v8/include/v8-function-callback.h`, `v8/include/v8-isolate.h`, `v8/include/v8-local-handle.h`, `v8/include/v8-value.h` |
| `v8_export_binding.cc` | `<stdint.h>`; then, in one block: the raw header of every interface that has an export, the binding table, `wasm_env.h`, `v8_wasm_env.h`, `v8_wasm_values.h`, `v8/include/v8-local-handle.h`, `v8/include/v8-value.h` |

A raw header is included as the binding description names it. The binding table is in the directory of `--gen-include-dir`, `v8_wasm_env.h` and `v8_wasm_values.h` are in that of `--engine-include-dir`, and `wasm_env.h` is in that of `--core-include-dir` (G10.1).

- **G12.5** *Names of the hand-written code.* The generated code uses these names of the support code and of the hand-written engine layer, and no other. A change to one of them is a change to the generator.

| Name | Used for |
|---|---|
| `WasmEnv::ForImport()`, of the support code | steps 1 and 2 of E5.2, in the fast function of an import and in the slow one: the env, or null |
| `ArgFromV8(context_, info_[i], &p)`, `SetResult(info_, value)` | the arguments and the result of an import, in its slow function |
| `V8WasmEnv::ExportCall call_(env, V8Export::<name>)`, `call_.isolate()`, `call_.Run`, `RunI32`, `RunI64`, `RunF32`, `RunF64` | a raw export function |
| `ArgToV8(call_.isolate(), p)` | the arguments of an export |

- **G12.6** *The list of the files.* With `--sources-gni-out=FILE`, the generator writes a GN file with one list, as G7.6 says for the IDL generator: the three files, sorted by name, each as a path from the root of the source tree. With the default of `--gen-include-dir` the list is `cobalt_wasm_gen_v8_sources`.

*Example.* The slow function of the import `cobalt_system.set_timer`, from `cobalt/wasm/gen/v8/v8_import_binding.cc`:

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

Its fast function, in the same file, gets the env in the same way, and calls the raw function. The slow function of `cobalt_player.get_info` has the parameter `info` of the binding description next to its own `info_`: a name that the generator adds ends in an underscore, and no name of the description does (G11.3).

The only export of the source tree with a result is `cobalt_runtime_abi_version`, which has no parameter. This raw function is from the `v8_export_binding.cc` that the generator writes when `app` (10.2 of the specification) is among the IDL files:

```cpp
// cobalt_app_on_deep_link: [i32] -> [i32]
uint32_t cobalt_app_on_deep_link(WasmEnv& env, uint32_t payload_size) {
  V8WasmEnv::ExportCall call_(env, V8Export::cobalt_app_on_deep_link);
  v8::Local<v8::Value> args_[] = {
      ArgToV8(call_.isolate(), payload_size),
  };
  return call_.RunI32(args_);
}
```

# Part IV. Generator Tests

Each generator has its tests in its own folder: the test code in `tests/`, and what the tests read in `testdata/`. So the tests of the IDL generator are in `cobalt/wasm/tools/widl/tests/`, and those of the engine generator for V8 in `cobalt/wasm/tools/v8_binding/tests/`. The tests need Python only: no formatter, no compiler, no network. Each file is run by itself, as `python3 widl/tests/lexer_test.py` from `cobalt/wasm/tools/`, and all the files of one generator with `python3 -m unittest discover -s widl/tests -p '*_test.py'` or with `-s v8_binding/tests`.

## 13. IDL generator tests

### 13.1 The test files

The tests of the IDL generator are in these files of `widl/tests/`. `testing_util.py`, in the same folder, has the helpers that they share.

| File | What it tests |
|---|---|
| `lexer_test.py` | `widl/lexer.py` alone: the tokens and their places, numbers, strings, `#include`, the comments that are kept, line ends, the place of the end of the file, and the tokens that the IDL does not have |
| `parser_test.py` | `widl/parser.py` alone: the forms of names (R5.1, R5.2), the node of each kind of declaration, the type of a constant with its place, expressions and their precedence, arrays inside arrays, optional types (R6.49), the 64 levels of G5.7, syntax errors, and which comments a declaration gets |
| `analyzer_test.py` | `widl/analyzer.py`: the order of the files (G4.5), names, constant expressions, constants whose type is a typedef (R6.13), layouts, Wasm types, signatures of callback types, headers of payloads, optional types (6.13 of the specification), generated names, and that a broken declaration is given up with one message (G5.4) |
| `rule_cases_test.py` | every case of `testdata/errors/` and `testdata/ok/`, through the whole front end (13.2): one test for each case, and one that the cases are found |
| `emit_cpp_test.py` | the C++ text: the glue of one small interface, function by function (16.9 of the specification); the frame and the includes of a file (G7.1), the order (G7.2 to G7.4), `alignas(8)` (R16.11), constants (G7.5), nested arrays in an import and in an export (R16.35, R16.38), the size of a payload and how it is written, with addresses in the guest's memory and with the fast and the slow path (R16.37 to R16.41), the two structs of an indirect struct (R16.9, R16.31), `IsValid` of enums and plain structs, and the `DCHECK`s of R16.43, an `OPTIONAL` as a field and as a parameter of an import, of an export and of a callback type (R16.10, R16.34, R16.38), comments and echoes (G6.6, G6.7); the first comments of every file (G6.5); `sources.gni` (G7.6) |
| `emit_rust_test.py` | the Rust text: the glue of the same small interface, function by function (17.8 of the specification); `use` lines (G8.1), `lib.rs` (G8.2), the order (G8.3 to G8.5), the closure `f_` and its result (R17.38), enum constants (R17.8), types of `runtime` (R17.41); what the glue of a payload has, and that it has no code for a struct or an enum (R17.33, R17.36, R17.40); an `OPTIONAL` as a field and as a parameter, with its layout checks (R17.9, R17.27, R17.35); the first comments of every file (G6.5); `lib.rs` with the support files in another directory (G8.2) |
| `emit_description_test.py` | the binding description: the raw parameters of strings, arrays and payloads, `version`, the order, the interfaces that are left out, `raw_header`, one function on each line (chapter 9); no comment (G6.5) |
| `widl_gen_test.py` | the command line: the options, the exit status (G3.3), a run that only checks (G3.2), all or nothing (G6.1), `--werror`, the formatter options with a stand-in for a formatter, and that the output is the same for two runs (G6.2); the order of the input files: every order gives the same files where the includes fix the order of the interfaces, as in `zoo` and in `wide`, and between files of which neither includes the other it changes only what follows the order of the IDL files (G4.5), which is the order of the interfaces in the binding description, and the order of the functions of G7.4 in a glue file; `--sources-gni-out` and `--rust-support-dir`; what the include directories can be (G7.6) |

The tests of the two emitters have the whole glue of one small interface in their own code, function by function: an import with a string, an array, `T*`, `ARRAY(T)*`, an enum and a callback, and exports with and without a payload. A second small interface has an `OPTIONAL` in every place where one can be: as a field, and as a parameter of an import, of an export and of a callback type, of a plain struct, of an indirect struct and of a fixed-size array.

### 13.2 What the tests read

| In `widl/testdata/` | Content |
|---|---|
| `errors/` | the error cases: one small IDL file, or a directory of them, for each thing that the IDL generator refuses or warns about. The file says in comments which diagnostics it expects (`// expect: 12: error: [R6.30]`): the line, error or warning, and the rule. The run has to give exactly these, each as often as it is expected. A case with no such comment fails. |
| `ok/` | cases that are close to an error and have to be accepted, with no diagnostic |
| `runtime.widl` | the `runtime` that a case includes, if it has none of its own |
| `zoo/` | `runtime.widl`, `shapes.widl` and `zoo.widl`: the constructs of the IDL that a small example does not have (below) |
| `wide/` | `runtime.widl` and `wide.widl`: every way in which a 64-bit number can be a member (R16.11) |

The error cases cover 79 rules of the specification, which is every rule that a message of the generator cites, and the one rule of this document that a message cites: G5.7. The rules of chapters 4 to 8 that have no error case are those that an IDL file can't break: rules on how values are passed when the program runs (such as R6.3, R6.10, R6.38, R7.13 to R7.15), rules on what an author means (R6.11, R6.28), and R4.2.

Two more error cases are not files of `errors/`: one with a carriage return in a comment, and one that is not UTF-8 (R4.1). The pre-commit hooks of Cobalt would change such files. `rule_cases_test.py` has their bytes in its own code, and writes them into a temporary directory when it runs.

`zoo` has:

- arrays of arrays, two and three levels deep, of strings, of plain elements and of indirect structs, as parameters of imports and of exports and as fields;
- every type as a result: signed and unsigned, 32 and 64 bits, `float`, `double`, `bool`, an enum;
- every form of `*`: a number, a `bool`, an enum, a fixed-size array, a plain struct, a typedef, and buffers of structs, of numbers and of enums;
- fixed-size arrays and plain structs by value, in both directions;
- constants of every type, with every operator, and with the smallest value of each signed integer type and the largest of each unsigned one;
- typedefs of typedefs, of fixed-size arrays and of variable-length arrays;
- callback types with scalar parameters of every Wasm type, one with a parameter named `f`, one with more parameters than `MAX_CALLBACK_PARAMS`, two with payloads that hold nested arrays and indirect structs, and one that another interface declares;
- an enum with the value 2³¹, and one with the value 2³² − 1.

`wide` has `int64_t`, `uint64_t` and `double` after 32-bit and 1-byte members; typedefs of them, and typedefs of typedefs; fixed-size arrays of them, also inside one another; structs that have such members only inside another struct, or inside an array of structs; an indirect struct with them; and exports and callback types whose payload headers have them.

The IDL files of the source tree, and the `app.widl` of 10.2 of the specification, are not among the files that the tests read: where a test has an interface with one of their names, it is a small one of its own. The tests read no file of `cobalt/wasm/idl/` or of `cobalt/wasm/gen/`, and they do not compare anything with the code blocks of the three documents.

### 13.3 The generated code

The tests of 13.1 check what the scripts write, as text. Whether that text is right is checked by building and running it, which needs a C++ compiler, a Rust compiler and a Wasm engine. Such tests exist for `zoo` and `wide`, and are not in the tree yet. The support code that they need is: `cobalt/wasm/host/core/` for C++, and `cobalt/wasm/guest/` for Rust. The test interfaces of 13.2 are not among the IDL files of the product, so their generated code needs tests of its own.

## 14. V8 engine generator tests

### 14.1 The test files

The tests of the engine generator are in these files of `v8_binding/tests/`. `v8_testing_util.py`, in the same folder, has the helpers that they share.

| File | What it tests |
|---|---|
| `description_test.py` | `v8_binding/description.py` alone: each thing that it refuses (chapter 11), with the place that the message names, and what is near to it and is accepted |
| `emit_test.py` | `v8_binding/emit.py` alone: the three files (G12.1 to G12.5): the table, the fast and the slow function of an import, the function of an export, the includes; `sources.gni` (G12.6) |
| `v8_binding_gen_test.py` | the command line: the options and the exit status (G10.1, G10.2), the formatter option with a stand-in for a formatter, all or nothing, the same output for two runs, and one run from a description to the three files; `--sources-gni-out` (G12.6); what the include directories can be (G7.6) |

### 14.2 What the tests read

The tests read hand-written binding descriptions, in `v8_binding/testdata/` and in the test code. They never run the IDL generator: the binding description is the whole contract between the two (G1.2).

Those of `v8_binding/testdata/` are `examples_description.json` and `matrix_description.json`. `examples_description.json` has three interfaces that are made up for the tests, `runtime`, `player` and `demo`: its `player` is not the interface of the source tree. `matrix_description.json` has every Wasm type as a parameter and as a result, interfaces with imports only, with exports only and with no function, and names that are near to the names that the generator adds.
