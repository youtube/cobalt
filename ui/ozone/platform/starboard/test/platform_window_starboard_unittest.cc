// Copyright 2025 The Cobalt Authors. All Rights Reserved.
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

#include "ui/ozone/platform/starboard/platform_window_starboard.h"

#include "base/functional/bind.h"
#include "base/test/scoped_command_line.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/events/base_event_utils.h"
#include "ui/events/event.h"
#include "ui/events/event_utils.h"
#include "ui/events/types/event_type.h"
#include "ui/ozone/platform/starboard/platform_screen_starboard.h"
#include "ui/ozone/platform/starboard/test/starboard_test_helper.h"

namespace ui {
namespace {

// Helper function to create a basic event.
ui::Event* CreateTestEvent() {
  return new ui::MouseEvent(ui::EventType::kMousePressed, gfx::Point(0, 0),
                            gfx::Point(0, 0), base::TimeTicks::Now(), 0, 0);
}

// Creating the window adopts the size Starboard reports, a native size change
// is picked up, and Minimize() followed by Restore() recreates the SbWindow at
// the native size again.
TEST(PlatformWindowStarboardTest, CreateAndDestroy) {
  PlatformScreenStarboard screen;
  screen.InitScreen();

  TestPlatformWindowDelegate delegate;
  SbWindow created_window = kSbWindowInvalid;
  ui::PlatformWindowStarboard::SetWindowCreatedCallback(base::BindRepeating(
      [](SbWindow* out_window, SbWindow window) { *out_window = window; },
      &created_window));

  constexpr gfx::Rect kBounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kBounds);

  // Check initial bounds and screen bounds against the native Starboard window
  // size when no command-line override switch is present.
  EXPECT_TRUE(SbWindowIsValid(created_window));
  SbWindowSize sb_size{};
  EXPECT_TRUE(SbWindowGetSize(created_window, &sb_size));
  const gfx::Rect expected_bounds(kBounds.x(), kBounds.y(), sb_size.width,
                                  sb_size.height);
  EXPECT_EQ(window->GetBoundsInPixels(), expected_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), expected_bounds);

  // Report a native size that differs from the one Starboard created, so that
  // Restore() below has to change the bounds back.
  window->ProcessWindowSizeChangedEvent(sb_size.width + 1, sb_size.height + 1);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);

  // Verify Minimize() and Restore() recreate the native window and notify the
  // delegate that the bounds changed.
  window->Minimize();
  EXPECT_FALSE(window->IsVisible());
  window->Restore();
  EXPECT_TRUE(window->IsVisible());
  EXPECT_EQ(window->GetBoundsInPixels(), expected_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), expected_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 2);

  ui::PlatformWindowStarboard::ClearWindowCreatedCallback();

  // Destroy the window.
  window->Close();
  EXPECT_TRUE(delegate.closed());
}

// A resize requested by Chromium leaves the window and primary display at the
// size Starboard reports, because an SbWindow cannot be resized after it is
// created. The delegate is still notified.
TEST(PlatformWindowStarboardTest, SetBoundsInPixelsPreservesNativeBounds) {
  PlatformScreenStarboard screen;
  screen.InitScreen();

  SbWindow created_window = kSbWindowInvalid;
  ui::PlatformWindowStarboard::SetWindowCreatedCallback(base::BindRepeating(
      [](SbWindow* out_window, SbWindow window) { *out_window = window; },
      &created_window));

  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kInitialBounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kInitialBounds);

  EXPECT_TRUE(SbWindowIsValid(created_window));
  SbWindowSize sb_size{};
  EXPECT_TRUE(SbWindowGetSize(created_window, &sb_size));
  const gfx::Rect expected_bounds(kInitialBounds.x(), kInitialBounds.y(),
                                  sb_size.width, sb_size.height);

  constexpr gfx::Rect kRequestedBounds(150, 250, 350, 450);
  window->SetBoundsInPixels(kRequestedBounds);
  EXPECT_EQ(window->GetBoundsInPixels(), expected_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), expected_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);
  EXPECT_EQ(delegate.last_origin_changed(), false);

  window->SetBoundsInPixels(kRequestedBounds);
  EXPECT_EQ(window->GetBoundsInPixels(), expected_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), expected_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 2);

  ui::PlatformWindowStarboard::ClearWindowCreatedCallback();
}

// A resize requested through SetBoundsInDIP leaves the window and primary
// display at the native size, and still notifies the delegate with
// origin_changed=false.
TEST(PlatformWindowStarboardTest, SetBoundsInDIPPreservesNativeBounds) {
  PlatformScreenStarboard screen;
  screen.InitScreen();

  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kInitialBounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kInitialBounds);
  const gfx::Rect native_bounds = window->GetBoundsInPixels();

  window->SetBoundsInDIP(gfx::Rect(150, 250, 350, 450));
  EXPECT_EQ(window->GetBoundsInPixels(), native_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), native_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);
  EXPECT_EQ(delegate.last_origin_changed(), false);
}

// A resize requested by Chromium while the window is minimized, when there is
// no SbWindow, is also ignored, and Restore() brings the window back at the
// native size.
TEST(PlatformWindowStarboardTest, SetBoundsInPixelsIgnoredWhileMinimized) {
  PlatformScreenStarboard screen;
  screen.InitScreen();

  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kInitialBounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kInitialBounds);
  const gfx::Rect native_bounds = window->GetBoundsInPixels();

  window->Minimize();
  EXPECT_FALSE(window->IsVisible());

  constexpr gfx::Rect kRequestedBounds(150, 250, 350, 450);
  window->SetBoundsInPixels(kRequestedBounds);
  EXPECT_EQ(window->GetBoundsInPixels(), native_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), native_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);

  window->Restore();
  EXPECT_TRUE(window->IsVisible());
  EXPECT_EQ(window->GetBoundsInPixels(), native_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), native_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);
}

// An event dispatched to the window reaches the delegate and stops
// propagating.
TEST(PlatformWindowStarboardTest, DispatchEvent) {
  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kBounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kBounds);

  ui::Event* event = CreateTestEvent();
  const auto result = window->DispatchEvent(event);
  const auto dispatched_event_type = delegate.dispatched_event_type();
  EXPECT_TRUE(dispatched_event_type.has_value());
  EXPECT_EQ(dispatched_event_type.value(), ui::EventType::kMousePressed);

  EXPECT_EQ(result, ui::POST_DISPATCH_STOP_PROPAGATION);

  delete event;
}

// A native size change reported by Starboard updates the window bounds and
// notifies the delegate.
TEST(PlatformWindowStarboardTest, ProcessWindowSizeChangedEvent) {
  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kInitial_bounds(100, 200, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kInitial_bounds);

  constexpr int kNewWidth = 500;
  constexpr int kNewHeight = 600;
  window->ProcessWindowSizeChangedEvent(kNewWidth, kNewHeight);

  constexpr gfx::Rect kExpected_bounds(100, 200, 500, 600);
  EXPECT_EQ(window->GetBoundsInPixels(), kExpected_bounds);
  EXPECT_EQ(delegate.bounds_changed_count(), 1);
}

// With --content-shell-host-window-size set, the window and primary display
// bounds follow the size Starboard reports, both at creation and after a
// native size change.
TEST(PlatformWindowStarboardTest,
     CreateWithHostWindowSizeSwitchUsesRequestedBoundsAndUpdatesScreen) {
  // Append the host window size switch via ScopedCommandLine to exercise the
  // explicit override path in PlatformWindowStarboard::Show().
  base::test::ScopedCommandLine scoped_command_line;
  scoped_command_line.GetProcessCommandLine()->AppendSwitchASCII(
      "content-shell-host-window-size", "300x400");

  // Initialize a PlatformScreenStarboard instance to verify that creating and
  // resizing the window updates the primary display bounds.
  PlatformScreenStarboard screen;
  screen.InitScreen();

  SbWindow created_window = kSbWindowInvalid;
  ui::PlatformWindowStarboard::SetWindowCreatedCallback(base::BindRepeating(
      [](SbWindow* out_window, SbWindow window) { *out_window = window; },
      &created_window));

  TestPlatformWindowDelegate delegate;
  constexpr gfx::Rect kBounds(0, 0, 300, 400);
  std::unique_ptr<ui::PlatformWindowStarboard> window =
      std::make_unique<ui::PlatformWindowStarboard>(&delegate, kBounds);

  // Verify that both the window bounds and primary screen display bounds match
  // the size reported by SbWindowGetSize().
  EXPECT_TRUE(SbWindowIsValid(created_window));
  SbWindowSize sb_size{};
  EXPECT_TRUE(SbWindowGetSize(created_window, &sb_size));
  const gfx::Rect expected_initial_bounds(kBounds.x(), kBounds.y(),
                                          sb_size.width, sb_size.height);
  EXPECT_EQ(window->GetBoundsInPixels(), expected_initial_bounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), expected_initial_bounds);

  // Verify that subsequent window size change events update both the window
  // bounds and the primary display bounds in PlatformScreenStarboard.
  constexpr gfx::Rect kResizedBounds(0, 0, 1280, 720);
  window->ProcessWindowSizeChangedEvent(kResizedBounds.width(),
                                        kResizedBounds.height());
  EXPECT_EQ(window->GetBoundsInPixels(), kResizedBounds);
  EXPECT_EQ(screen.GetPrimaryDisplay().bounds(), kResizedBounds);

  ui::PlatformWindowStarboard::ClearWindowCreatedCallback();
}
}  // namespace
}  // namespace ui
