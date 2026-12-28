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

#include "cobalt/wasm/v8/v8_wasm_env.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/check.h"
#include "base/strings/stringprintf.h"
#include "base/task/single_thread_task_runner.h"
#include "cobalt/wasm/gen/host/runtime_host.h"
#include "gin/converter.h"
#include "gin/test/v8_test.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-script.h"
#include "v8/include/v8-wasm.h"

namespace cobalt::wasm {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kHostVersion =
    COBALT_RUNTIME_ABI_VERSION_MAJOR << 16 | COBALT_RUNTIME_ABI_VERSION_MINOR;

void Append(Bytes& to, const Bytes& from) {
  to.insert(to.end(), from.begin(), from.end());
}

// Signed LEB128. For the small sizes and counts of these modules, it is also
// their unsigned LEB128, with a byte more at times.
Bytes Leb(int32_t value) {
  Bytes bytes;
  while (value < -64 || value > 63) {
    bytes.push_back((value & 0x7F) | 0x80);
    value >>= 7;
  }
  bytes.push_back(value & 0x7F);
  return bytes;
}

void AppendSection(Bytes& module, uint8_t id, const Bytes& content) {
  module.push_back(id);
  Append(module, Leb(static_cast<int32_t>(content.size())));
  Append(module, content);
}

void AppendExport(Bytes& exports,
                  std::string_view name,
                  uint8_t kind,
                  uint8_t index) {
  exports.push_back(static_cast<uint8_t>(name.size()));
  exports.insert(exports.end(), name.begin(), name.end());
  exports.push_back(kind);
  exports.push_back(index);
}

// A module with a memory and every export of the IDL files. If `version` is
// null, it has no `cobalt_runtime_abi_version`, and without `has_run_viii` no
// `cobalt_runtime_run_viii`. If `traps`, `cobalt_runtime_abi_version` traps.
Bytes MakeModule(std::optional<uint32_t> version,
                 bool has_run_viii = true,
                 bool traps = false) {
  constexpr uint8_t kI32 = 0x7F;
  constexpr uint8_t kFunction = 0;
  constexpr uint8_t kMemory = 2;
  Bytes module = {0, 'a', 's', 'm', 1, 0, 0, 0};
  // Types: () -> i32, and the four run functions, with 1 to 4 parameters.
  AppendSection(module, 1,
                {5,    0x60, 0,    1,    kI32, 0x60, 1,    kI32, 0,
                 0x60, 2,    kI32, kI32, 0,    0x60, 3,    kI32, kI32,
                 kI32, 0,    0x60, 4,    kI32, kI32, kI32, kI32, 0});
  AppendSection(module, 3, {5, 0, 1, 2, 3, 4});
  AppendSection(module, 5, {1, 0, 1});
  Bytes exports = {
      static_cast<uint8_t>(4 + (version ? 1 : 0) + (has_run_viii ? 1 : 0))};
  AppendExport(exports, "memory", kMemory, 0);
  AppendExport(exports, "cobalt_runtime_run_v", kFunction, 1);
  AppendExport(exports, "cobalt_runtime_run_vi", kFunction, 2);
  AppendExport(exports, "cobalt_runtime_run_vii", kFunction, 3);
  if (has_run_viii) {
    AppendExport(exports, "cobalt_runtime_run_viii", kFunction, 4);
  }
  if (version) {
    AppendExport(exports, "cobalt_runtime_abi_version", kFunction, 0);
  }
  AppendSection(module, 7, exports);
  // Bodies: `i32.const version`, and four empty ones.
  const Bytes constant = Leb(static_cast<int32_t>(version.value_or(0)));
  Bytes code = {5, static_cast<uint8_t>(constant.size() + 3), 0, 0x41};
  Append(code, constant);
  if (traps) {
    code = {5, 3, 0, 0x00};
  }
  Append(code, {0x0B, 2, 0, 0x0B, 2, 0, 0x0B, 2, 0, 0x0B, 2, 0, 0x0B});
  AppendSection(module, 10, code);
  return module;
}

class V8WasmEnvTest : public gin::V8Test {
 protected:
  // Instantiates `bytes` and attaches the instance to an env. Returns the
  // error of Attach(), or an empty string if it succeeded. If `fault_first`,
  // the instance has faulted before, as a start function can make it.
  std::string Attach(const Bytes& bytes, bool fault_first = false) {
    v8::Isolate* isolate = instance_->isolate();
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = context_.Get(isolate);
    std::unique_ptr<V8WasmEnv> env = V8WasmEnv::Create(
        context, base::SingleThreadTaskRunner::GetCurrentDefault());
    CHECK(env);
    v8::Local<v8::Value> module =
        v8::WasmModuleObject::Compile(isolate, {bytes.data(), bytes.size()})
            .ToLocalChecked();
    v8::Local<v8::Value> instantiate =
        v8::Script::Compile(
            context,
            gin::StringToV8(isolate, "(m) => new WebAssembly.Instance(m)"))
            .ToLocalChecked()
            ->Run(context)
            .ToLocalChecked();
    v8::Local<v8::Value> instance =
        instantiate.As<v8::Function>()
            ->Call(context, v8::Undefined(isolate), 1, &module)
            .ToLocalChecked();
    if (fault_first) {
      env->Fault();
    }
    std::string error;
    EXPECT_EQ(env->Attach(instance.As<v8::Object>(), &error), error.empty());
    return error;
  }
};

TEST_F(V8WasmEnvTest, AttachesModuleOfTheVersionOfTheHost) {
  EXPECT_EQ(Attach(MakeModule(kHostVersion)), "");
}

TEST_F(V8WasmEnvTest, RefusesModuleOfAnotherVersion) {
  const std::string error = base::StringPrintf(
      "the module is built for the Cobalt Wasm ABI 7.9, and the host has %u.%u",
      COBALT_RUNTIME_ABI_VERSION_MAJOR, COBALT_RUNTIME_ABI_VERSION_MINOR);
  EXPECT_EQ(Attach(MakeModule(7 << 16 | 9)), error);
  // Also if it lacks an export that the host has.
  EXPECT_EQ(Attach(MakeModule(7 << 16 | 9, /*has_run_viii=*/false)), error);
  EXPECT_THAT(Attach(MakeModule(0x80010002)), ::testing::HasSubstr("32769.2"));
  EXPECT_NE(Attach(MakeModule(kHostVersion + 1)), "");
  EXPECT_NE(Attach(MakeModule(kHostVersion - 1)), "");
}

TEST_F(V8WasmEnvTest, RefusesModuleWithoutVersion) {
  const std::string error = base::StringPrintf(
      "the module does not tell its ABI version, and the host needs the Cobalt "
      "Wasm ABI %u.%u",
      COBALT_RUNTIME_ABI_VERSION_MAJOR, COBALT_RUNTIME_ABI_VERSION_MINOR);
  EXPECT_EQ(Attach(MakeModule(std::nullopt)), error);
  EXPECT_EQ(Attach(MakeModule(std::nullopt, /*has_run_viii=*/false)), error);
}

TEST_F(V8WasmEnvTest, RefusesInstanceThatFaults) {
  const std::string error =
      "the instance faulted before it told its ABI version";
  EXPECT_EQ(Attach(MakeModule(kHostVersion, /*has_run_viii=*/true,
                              /*traps=*/true)),
            error);
  EXPECT_EQ(Attach(MakeModule(kHostVersion), /*fault_first=*/true), error);
}

TEST_F(V8WasmEnvTest, RefusesModuleWithoutAnExport) {
  EXPECT_EQ(Attach(MakeModule(kHostVersion, /*has_run_viii=*/false)),
            "the instance does not export cobalt_runtime_run_viii");
}

}  // namespace
}  // namespace cobalt::wasm
