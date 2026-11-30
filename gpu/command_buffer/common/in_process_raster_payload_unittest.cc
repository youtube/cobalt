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

#include "gpu/command_buffer/common/in_process_raster_payload.h"

#include <memory>
#include <utility>

#include "base/memory/scoped_refptr.h"
#include "cc/paint/display_item_list.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace gpu {
namespace raster {
namespace {

// The payload holds a ref to |list|, so tests can tell when it is freed.
InProcessRasterPayload* CreatePayload(
    scoped_refptr<const cc::DisplayItemList> list) {
  auto* payload = new InProcessRasterPayload();
  payload->display_item_list = std::move(list);
  return payload;
}

TEST(InProcessRasterPayloadRegistryTest, TakeTransfersOwnership) {
  auto& registry = InProcessRasterPayloadRegistry::GetInstance();
  int owner = 0;
  auto list = base::MakeRefCounted<cc::DisplayItemList>();
  InProcessRasterPayload* payload = CreatePayload(list);
  registry.Register(payload, &owner);

  ASSERT_TRUE(registry.Take(payload));
  std::unique_ptr<InProcessRasterPayload> taken(payload);
  EXPECT_EQ(taken->display_item_list, list);

  // A taken payload is no longer owned or freed by the registry.
  EXPECT_FALSE(registry.Take(payload));
  registry.ClearForOwner(&owner);
  EXPECT_FALSE(list->HasOneRef());
}

TEST(InProcessRasterPayloadRegistryTest, ClearForOwnerFreesOwnPayloads) {
  auto& registry = InProcessRasterPayloadRegistry::GetInstance();
  int owner = 0;
  auto list = base::MakeRefCounted<cc::DisplayItemList>();
  registry.Register(CreatePayload(list), &owner);
  EXPECT_FALSE(list->HasOneRef());

  registry.ClearForOwner(&owner);
  EXPECT_TRUE(list->HasOneRef());
}

// Tearing down one context must not free another context's in-flight payloads.
TEST(InProcessRasterPayloadRegistryTest,
     ClearForOwnerKeepsOtherOwnersPayloads) {
  auto& registry = InProcessRasterPayloadRegistry::GetInstance();
  int destroyed_context = 1;
  int live_context = 2;
  auto destroyed_list = base::MakeRefCounted<cc::DisplayItemList>();
  auto live_list = base::MakeRefCounted<cc::DisplayItemList>();
  registry.Register(CreatePayload(destroyed_list), &destroyed_context);
  InProcessRasterPayload* live_payload = CreatePayload(live_list);
  registry.Register(live_payload, &live_context);

  registry.ClearForOwner(&destroyed_context);
  EXPECT_TRUE(destroyed_list->HasOneRef());
  EXPECT_FALSE(live_list->HasOneRef());

  // The live context's payload can still be consumed by the service.
  ASSERT_TRUE(registry.Take(live_payload));
  std::unique_ptr<InProcessRasterPayload> taken(live_payload);
  EXPECT_EQ(taken->display_item_list, live_list);
}

}  // namespace
}  // namespace raster
}  // namespace gpu
