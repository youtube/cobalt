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

#include "starboard/android/shared/video_surface_registry.h"

#include <cstdint>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace starboard {
namespace {

struct Bounds {
  int id;
  int x;
  int y;
  int width;
  int height;
};

class FakeDelegate : public PunchOutSurfaceRegistry::Delegate {
 public:
  void* CreateSurface(int id) override {
    created.push_back(id);
    return fail_create ? nullptr : SurfaceFor(id);
  }
  void SetSurfaceBounds(int id, int x, int y, int width, int height) override {
    bounds.push_back({id, x, y, width, height});
  }
  void DestroySurface(int id) override { destroyed.push_back(id); }

  static void* SurfaceFor(int id) {
    return reinterpret_cast<void*>(static_cast<intptr_t>(0x1000 + id));
  }

  bool fail_create = false;
  std::vector<int> created;
  std::vector<Bounds> bounds;
  std::vector<int> destroyed;
};

SbPlayer FakePlayer(intptr_t value) {
  return reinterpret_cast<SbPlayer>(value);
}

TEST(PunchOutSurfaceRegistryTest, MainPlayerUsesSharedSurface) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);

  auto reservation = registry.Reserve(/*is_sub_player=*/false);

  EXPECT_EQ(reservation.id, PunchOutSurfaceRegistry::kSharedSurfaceId);
  EXPECT_EQ(reservation.surface, nullptr);
  EXPECT_TRUE(delegate.created.empty());
}

TEST(PunchOutSurfaceRegistryTest, SubPlayerGetsExtraSurfaceEvenIfCreatedFirst) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);

  auto sub = registry.Reserve(/*is_sub_player=*/true);
  auto main = registry.Reserve(/*is_sub_player=*/false);

  EXPECT_GT(sub.id, 0);
  EXPECT_EQ(sub.surface, FakeDelegate::SurfaceFor(sub.id));
  EXPECT_EQ(main.id, PunchOutSurfaceRegistry::kSharedSurfaceId);
  EXPECT_EQ(delegate.created, std::vector<int>{sub.id});
}

TEST(PunchOutSurfaceRegistryTest, SecondMainPlayerGetsExtraSurface) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);

  auto first = registry.Reserve(/*is_sub_player=*/false);
  auto second = registry.Reserve(/*is_sub_player=*/false);

  EXPECT_EQ(first.id, PunchOutSurfaceRegistry::kSharedSurfaceId);
  EXPECT_GT(second.id, 0);
  EXPECT_NE(second.surface, nullptr);
}

TEST(PunchOutSurfaceRegistryTest, FallsBackToSharedSurfaceIfCreateFails) {
  FakeDelegate delegate;
  delegate.fail_create = true;
  PunchOutSurfaceRegistry registry(&delegate);

  auto sub = registry.Reserve(/*is_sub_player=*/true);
  EXPECT_EQ(sub.id, PunchOutSurfaceRegistry::kSharedSurfaceId);

  // The shared surface is taken now, so a further player gets nothing.
  auto other = registry.Reserve(/*is_sub_player=*/true);
  EXPECT_EQ(other.id, 0);
  EXPECT_EQ(other.surface, nullptr);

  // Each failed extra surface is destroyed, so its view doesn't leak.
  EXPECT_EQ(delegate.destroyed.size(), 2u);
}

TEST(PunchOutSurfaceRegistryTest, SetBoundsMovesOnlyExtraSurfaces) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);
  const SbPlayer main_player = FakePlayer(1);
  const SbPlayer sub_player = FakePlayer(2);

  auto main = registry.Reserve(/*is_sub_player=*/false);
  registry.Attach(main, main_player);
  auto sub = registry.Reserve(/*is_sub_player=*/true);
  registry.Attach(sub, sub_player);

  EXPECT_FALSE(registry.SetBounds(main_player, 0, 0, 1920, 1080));
  EXPECT_TRUE(registry.SetBounds(sub_player, 1568, 868, 320, 180));
  ASSERT_EQ(delegate.bounds.size(), 1u);
  EXPECT_EQ(delegate.bounds[0].id, sub.id);
  EXPECT_EQ(delegate.bounds[0].x, 1568);
  EXPECT_EQ(delegate.bounds[0].y, 868);
  EXPECT_EQ(delegate.bounds[0].width, 320);
  EXPECT_EQ(delegate.bounds[0].height, 180);
}

TEST(PunchOutSurfaceRegistryTest, DetachReleasesSurfaces) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);
  const SbPlayer main_player = FakePlayer(1);
  const SbPlayer sub_player = FakePlayer(2);

  auto main = registry.Reserve(/*is_sub_player=*/false);
  registry.Attach(main, main_player);
  auto sub = registry.Reserve(/*is_sub_player=*/true);
  registry.Attach(sub, sub_player);

  EXPECT_EQ(registry.Detach(sub_player), sub.id);
  EXPECT_FALSE(registry.SetBounds(sub_player, 0, 0, 10, 10));
  registry.DestroySurface(sub.id);
  EXPECT_EQ(delegate.destroyed, std::vector<int>{sub.id});

  // Detaching the main player frees the shared surface for the next one.
  EXPECT_EQ(registry.Detach(main_player), 0);
  auto next = registry.Reserve(/*is_sub_player=*/false);
  EXPECT_EQ(next.id, PunchOutSurfaceRegistry::kSharedSurfaceId);
}

TEST(PunchOutSurfaceRegistryTest, CancelUndoesReservation) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);

  auto main = registry.Reserve(/*is_sub_player=*/false);
  registry.Cancel(main);
  EXPECT_EQ(registry.Reserve(/*is_sub_player=*/false).id,
            PunchOutSurfaceRegistry::kSharedSurfaceId);

  auto sub = registry.Reserve(/*is_sub_player=*/true);
  registry.Cancel(sub);
  EXPECT_EQ(delegate.destroyed, std::vector<int>{sub.id});
}

TEST(PunchOutSurfaceRegistryTest, UnknownPlayerIsIgnored) {
  FakeDelegate delegate;
  PunchOutSurfaceRegistry registry(&delegate);

  EXPECT_FALSE(registry.SetBounds(FakePlayer(42), 0, 0, 10, 10));
  EXPECT_EQ(registry.Detach(FakePlayer(42)), 0);
  registry.DestroySurface(0);
  EXPECT_TRUE(delegate.destroyed.empty());
}

}  // namespace
}  // namespace starboard
