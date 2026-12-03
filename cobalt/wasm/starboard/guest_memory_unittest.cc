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

#include "cobalt/wasm/starboard/guest_memory.h"

#include <memory>
#include <string>

#include "gin/converter.h"
#include "gin/test/v8_test.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-script.h"
#include "v8/include/v8-wasm.h"

namespace cobalt {
namespace {

constexpr uint32_t kPageSize = 65536;

class GuestMemoryTest : public gin::V8Test {
 protected:
  void SetUp() override {
    gin::V8Test::SetUp();
    v8::Isolate* isolate = instance_->isolate();
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = isolate->GetCurrentContext();
    v8::Local<v8::Value> memory =
        v8::Script::Compile(
            context,
            gin::StringToV8(isolate, "new WebAssembly.Memory({initial: 1})"))
            .ToLocalChecked()
            ->Run(context)
            .ToLocalChecked();
    ASSERT_TRUE(memory->IsWasmMemoryObject());
    memory_.Reset(isolate, memory.As<v8::WasmMemoryObject>());
  }

  v8::Local<v8::WasmMemoryObject> NewMemory(const char* descriptor) {
    v8::Isolate* isolate = instance_->isolate();
    v8::Local<v8::Context> context = isolate->GetCurrentContext();
    const std::string source =
        std::string("new WebAssembly.Memory(") + descriptor + ")";
    v8::Local<v8::Value> memory =
        v8::Script::Compile(context, gin::StringToV8(isolate, source))
            .ToLocalChecked()
            ->Run(context)
            .ToLocalChecked();
    CHECK(memory->IsWasmMemoryObject());
    return memory.As<v8::WasmMemoryObject>();
  }

  // IsFixedSize() of a new WebAssembly.Memory(`descriptor`).
  bool IsFixedSize(const char* descriptor) {
    v8::Isolate* isolate = instance_->isolate();
    v8::HandleScope handle_scope(isolate);
    v8::Global<v8::WasmMemoryObject> memory(isolate, NewMemory(descriptor));
    GuestMemory guest(isolate, memory);
    return guest.IsFixedSize();
  }

  void TearDown() override {
    memory_.Reset();
    gin::V8Test::TearDown();
  }

  v8::Global<v8::WasmMemoryObject> memory_;
};

TEST_F(GuestMemoryTest, ResolvesRangesInsideMemory) {
  GuestMemory memory(instance_->isolate(), memory_);
  uint8_t* base = memory.Bytes(0, 1);
  ASSERT_TRUE(base);
  EXPECT_EQ(memory.Bytes(kPageSize - 4, 4), base + kPageSize - 4);
  EXPECT_EQ(memory.Array(8, 4, 16), base + 8);
}

TEST_F(GuestMemoryTest, RejectsEmptyAndOutOfBoundsRanges) {
  GuestMemory memory(instance_->isolate(), memory_);
  EXPECT_FALSE(memory.Bytes(0, 0));
  EXPECT_FALSE(memory.Bytes(kPageSize - 4, 5));
  EXPECT_FALSE(memory.Bytes(kPageSize, 1));
  EXPECT_FALSE(memory.Bytes(0xffffffff, 2));
  EXPECT_FALSE(memory.Array(0, kPageSize / 16 + 1, 16));
  EXPECT_FALSE(memory.Array(16, 0x80000000, 4));
}

TEST_F(GuestMemoryTest, FailsWithoutMemory) {
  v8::Global<v8::WasmMemoryObject> none;
  GuestMemory memory(instance_->isolate(), none);
  EXPECT_FALSE(memory.Bytes(0, 1));
}

TEST_F(GuestMemoryTest, IsFixedSizeOnlyIfTheMaximumIsTheSize) {
  EXPECT_TRUE(IsFixedSize("{initial: 2, maximum: 2}"));
  EXPECT_FALSE(IsFixedSize("{initial: 1}"));
  EXPECT_FALSE(IsFixedSize("{initial: 1, maximum: 2}"));
  EXPECT_FALSE(IsFixedSize("{initial: 1, maximum: 1, shared: true}"));
}

TEST_F(GuestMemoryTest, PinKeepsTheBytesAliveAfterTheMemoryIsGone) {
  v8::Isolate* isolate = instance_->isolate();
  std::shared_ptr<void> pin;
  uint8_t* bytes = nullptr;
  {
    v8::HandleScope handle_scope(isolate);
    v8::Global<v8::WasmMemoryObject> memory(
        isolate, NewMemory("{initial: 1, maximum: 1}"));
    GuestMemory guest(isolate, memory);
    bytes = guest.Bytes(16, 4);
    ASSERT_TRUE(bytes);
    bytes[0] = 0x5a;
    pin = guest.Pin();
    ASSERT_TRUE(pin);
    EXPECT_EQ(guest.Whole().size(), kPageSize);
  }
  isolate->LowMemoryNotification();
  // Still mapped and unchanged: a use after free would fail under ASan.
  EXPECT_EQ(bytes[0], 0x5a);
  pin.reset();
}

TEST_F(GuestMemoryTest, PinFailsWithoutMemory) {
  v8::Global<v8::WasmMemoryObject> none;
  GuestMemory memory(instance_->isolate(), none);
  EXPECT_FALSE(memory.Pin());
  EXPECT_FALSE(memory.IsFixedSize());
  EXPECT_TRUE(memory.Whole().empty());
}

}  // namespace
}  // namespace cobalt
