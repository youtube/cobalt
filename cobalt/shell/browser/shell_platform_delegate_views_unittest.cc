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

#include <memory>
#include <optional>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/test/allow_check_is_test_for_testing.h"
#include "base/test/task_environment.h"
#include "cobalt/shell/browser/shell_platform_delegate.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/accessibility/platform/ax_platform_for_test.h"
#include "ui/aura/env.h"
#include "ui/aura/test/test_screen.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host_platform.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/compositor/test/test_context_factories.h"
#include "ui/display/display.h"
#include "ui/display/display_list.h"
#include "ui/display/screen.h"
#include "ui/display/screen_base.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_widget_types.h"
#include "ui/gl/gl_implementation.h"
#include "ui/gl/test/gl_surface_test_support.h"
#include "ui/platform_window/stub/stub_window.h"
#include "ui/views/widget/widget.h"

namespace content {

namespace {

constexpr gfx::Size kFallbackWindowSize(1920, 1080);

void UpdatePrimaryDisplayBounds(const gfx::Rect& bounds) {
  auto* screen =
      static_cast<display::ScreenBase*>(display::Screen::GetScreen());
  display::Display display = screen->GetPrimaryDisplay();
  display.SetScaleAndBounds(display.device_scale_factor(), bounds);
  screen->display_list().UpdateDisplay(display,
                                       display::DisplayList::Type::PRIMARY);
}

// Simulates PlatformWindowStarboard's behavior during SbWindowCreate() and
// SetBoundsInPixels(): on construction it determines the native window bounds
// via the platform (mirroring SbWindowGetSize()) and synchronizes the primary
// display bounds; subsequent SetBoundsInPixels() calls update both the window
// bounds and primary display bounds while recording the call for assertions.
class FakeNativeStarboardWindow : public ui::StubWindow {
 public:
  FakeNativeStarboardWindow(ui::PlatformWindowDelegate* delegate,
                            const gfx::Rect& native_bounds,
                            std::vector<gfx::Rect>* set_bounds_calls)
      : ui::StubWindow(native_bounds),
        delegate_(delegate),
        bounds_(native_bounds),
        set_bounds_calls_(set_bounds_calls) {
    UpdatePrimaryDisplayBounds(native_bounds);
  }

  void SetBoundsInPixels(const gfx::Rect& bounds) override {
    set_bounds_calls_->push_back(bounds);
    const bool origin_changed = bounds_.origin() != bounds.origin();
    bounds_ = bounds;
    UpdatePrimaryDisplayBounds(bounds_);
    delegate_->OnBoundsChanged({origin_changed});
  }

  gfx::Rect GetBoundsInPixels() const override { return bounds_; }

  void SetBoundsInDIP(const gfx::Rect& bounds) override {
    SetBoundsInPixels(delegate_->ConvertRectToPixels(bounds));
  }

  gfx::Rect GetBoundsInDIP() const override {
    return delegate_->ConvertRectToDIP(bounds_);
  }

  void SetUseNativeFrame(bool use_native_frame) override {
    use_native_frame_ = use_native_frame;
  }

  bool ShouldUseNativeFrame() const override { return use_native_frame_; }

 private:
  raw_ptr<ui::PlatformWindowDelegate> delegate_;
  gfx::Rect bounds_;
  bool use_native_frame_ = false;
  raw_ptr<std::vector<gfx::Rect>> set_bounds_calls_;
};

class ScopedNativeWindowFactory : public aura::WindowTreeHostPlatform::
                                      PlatformWindowFactoryDelegateForTesting {
 public:
  explicit ScopedNativeWindowFactory(const gfx::Rect& native_bounds)
      : native_bounds_(native_bounds) {
    aura::WindowTreeHostPlatform::SetPlatformWindowFactoryDelegateForTesting(
        this);
  }

  ScopedNativeWindowFactory(const ScopedNativeWindowFactory&) = delete;
  ScopedNativeWindowFactory& operator=(const ScopedNativeWindowFactory&) =
      delete;

  ~ScopedNativeWindowFactory() override {
    aura::WindowTreeHostPlatform::SetPlatformWindowFactoryDelegateForTesting(
        nullptr);
  }

  std::unique_ptr<ui::PlatformWindow> Create(
      aura::WindowTreeHostPlatform* host) override {
    auto window = std::make_unique<FakeNativeStarboardWindow>(
        host, native_bounds_, &set_bounds_calls_);
    window->InitDelegateWithWidget(host, ++last_accelerated_widget_);
    return window;
  }

  const std::vector<gfx::Rect>& set_bounds_calls() const {
    return set_bounds_calls_;
  }

 private:
  gfx::Rect native_bounds_;
  gfx::AcceleratedWidget last_accelerated_widget_ = gfx::kNullAcceleratedWidget;
  std::vector<gfx::Rect> set_bounds_calls_;
};

class ShellPlatformDelegateViewsTest : public ::testing::Test {
 public:
  ShellPlatformDelegateViewsTest() = default;
  ~ShellPlatformDelegateViewsTest() override = default;

  static void SetUpTestSuite() {
    base::test::AllowCheckIsTestForTesting();
    if (gl::GetGLImplementation() == gl::kGLImplementationNone) {
      gl_display_ =
          gl::GLSurfaceTestSupport::InitializeOneOffWithStubBindings();
    }
  }

  static void TearDownTestSuite() {
    if (gl_display_) {
      gl::GLSurfaceTestSupport::ShutdownGL(gl_display_);
      gl_display_ = nullptr;
    }
  }

  void SetUp() override {
    if (!ui::ResourceBundle::HasSharedInstance()) {
      ui::ResourceBundle::InitSharedInstanceWithPakPath(base::FilePath());
    }
    ax_platform_.emplace();
    context_factories_ = std::make_unique<ui::TestContextFactories>(
        /*enable_pixel_output=*/false);
    if (!aura::Env::HasInstance()) {
      aura_env_ = aura::Env::CreateInstance();
    }
    aura::Env::GetInstance()->set_context_factory(
        context_factories_->GetContextFactory());
    test_screen_.reset(aura::TestScreen::Create(kFallbackWindowSize));
    display::Screen::SetScreenInstance(test_screen_.get());

    delegate_ = std::make_unique<ShellPlatformDelegate>();
    delegate_->Initialize(kFallbackWindowSize, /*is_visible=*/true);
  }

  void TearDown() override {
    if (created_window_) {
      delegate_->DestroyShell(nullptr);
      delegate_->CleanUp(nullptr);
      created_window_ = false;
    }
    delegate_.reset();
    display::Screen::SetScreenInstance(nullptr);
    test_screen_.reset();
    aura::Env::GetInstance()->set_context_factory(nullptr);
    aura_env_.reset();
    context_factories_.reset();
    ax_platform_.reset();
  }

 protected:
  aura::Window* CreateShellWindow(const gfx::Size& requested_size) {
    delegate_->CreatePlatformWindow(nullptr, requested_size);
    created_window_ = true;
    return delegate_->GetNativeWindow(nullptr);
  }

 private:
  static inline gl::GLDisplay* gl_display_ = nullptr;
  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::UI};
  std::optional<ui::AXPlatformForTest> ax_platform_;
  std::unique_ptr<ui::TestContextFactories> context_factories_;
  std::unique_ptr<aura::Env> aura_env_;
  std::unique_ptr<aura::TestScreen> test_screen_;
  std::unique_ptr<ShellPlatformDelegate> delegate_;
  bool created_window_ = false;
};

// Covers launching Cobalt on a 4K/8K Starboard TV whose native SbWindow is
// 3840x2160 without passing --window-size or --content-shell-host-window-size.
// ShellPlatformDelegate::CreatePlatformWindow() must preserve the 3840x2160
// native window, root view, and primary display bounds rather than resetting
// them to the 1920x1080 fallback (which renders YouTube in only the bottom-left
// quarter of the screen).
TEST_F(ShellPlatformDelegateViewsTest,
       PreservesNative4KWindowLargerThanFallback) {
  constexpr gfx::Rect kNative4KBounds(0, 0, 3840, 2160);
  ScopedNativeWindowFactory factory(kNative4KBounds);

  aura::Window* native_window = CreateShellWindow(kFallbackWindowSize);
  ASSERT_TRUE(native_window);
  views::Widget* widget =
      views::Widget::GetWidgetForNativeWindow(native_window);
  ASSERT_TRUE(widget);

  EXPECT_EQ(widget->GetWindowBoundsInScreen(), kNative4KBounds);
  EXPECT_EQ(native_window->GetHost()->GetBoundsInPixels(), kNative4KBounds);
  EXPECT_EQ(native_window->bounds(), kNative4KBounds);
  EXPECT_EQ(widget->GetRootView()->size(), kNative4KBounds.size());
  EXPECT_EQ(display::Screen::GetScreen()->GetPrimaryDisplay().bounds(),
            kNative4KBounds);
  for (const gfx::Rect& call : factory.set_bounds_calls()) {
    EXPECT_EQ(call, kNative4KBounds);
  }
}

// Covers launching Cobalt on a 720p Starboard TV whose native SbWindow is
// 1280x720 without passing --window-size or --content-shell-host-window-size.
// ShellPlatformDelegate::CreatePlatformWindow() must preserve the 1280x720
// native bounds without regressing smaller-than-1080p displays.
TEST_F(ShellPlatformDelegateViewsTest,
       PreservesNative720pWindowSmallerThanFallback) {
  constexpr gfx::Rect kNative720pBounds(0, 0, 1280, 720);
  ScopedNativeWindowFactory factory(kNative720pBounds);

  aura::Window* native_window = CreateShellWindow(kFallbackWindowSize);
  ASSERT_TRUE(native_window);
  views::Widget* widget =
      views::Widget::GetWidgetForNativeWindow(native_window);
  ASSERT_TRUE(widget);

  EXPECT_EQ(widget->GetWindowBoundsInScreen(), kNative720pBounds);
  EXPECT_EQ(native_window->GetHost()->GetBoundsInPixels(), kNative720pBounds);
  EXPECT_EQ(native_window->bounds(), kNative720pBounds);
  EXPECT_EQ(widget->GetRootView()->size(), kNative720pBounds.size());
  EXPECT_EQ(display::Screen::GetScreen()->GetPrimaryDisplay().bounds(),
            kNative720pBounds);
  for (const gfx::Rect& call : factory.set_bounds_calls()) {
    EXPECT_EQ(call, kNative720pBounds);
  }
}

// Covers launching Cobalt on a 4K Starboard TV when the platform explicitly
// passes --content-shell-host-window-size=3840x2160 (or
// --window-size=3840,2160) so that existing 4K device configurations remain
// compatible with the fix.
TEST_F(ShellPlatformDelegateViewsTest, PreservesExplicit4KWindowBounds) {
  constexpr gfx::Rect kExplicit4KBounds(0, 0, 3840, 2160);
  ScopedNativeWindowFactory factory(kExplicit4KBounds);

  aura::Window* native_window = CreateShellWindow(kExplicit4KBounds.size());
  ASSERT_TRUE(native_window);
  views::Widget* widget =
      views::Widget::GetWidgetForNativeWindow(native_window);
  ASSERT_TRUE(widget);

  EXPECT_EQ(widget->GetWindowBoundsInScreen(), kExplicit4KBounds);
  EXPECT_EQ(native_window->GetHost()->GetBoundsInPixels(), kExplicit4KBounds);
  EXPECT_EQ(native_window->bounds(), kExplicit4KBounds);
  EXPECT_EQ(widget->GetRootView()->size(), kExplicit4KBounds.size());
  EXPECT_EQ(display::Screen::GetScreen()->GetPrimaryDisplay().bounds(),
            kExplicit4KBounds);
}

}  // namespace

}  // namespace content
