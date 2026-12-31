// Copyright 2025 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "content/browser/renderer_host/render_widget_host_view_tvos_uiview.h"

#include <map>
#include <memory>
#include <variant>

#include "base/apple/owned_objc.h"
#include "base/strings/sys_string_conversions.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "components/input/native_web_keyboard_event.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/common/input/web_keyboard_event.h"
#include "ui/accessibility/platform/browser_accessibility_manager.h"
#include "ui/base/ime/mojom/ime_types.mojom-shared.h"
#include "ui/events/base_event_utils.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/keyboard_codes.h"

#if BUILDFLAG(IS_COBALT)
#import <GameController/GameController.h>

#include <set>

#include "components/input/web_input_event_builders_ios.h"
#endif

static void* kObservingContext = &kObservingContext;

namespace {

typedef NS_ENUM(NSInteger, RemoteButton) {
  kUp,
  kDown,
  kLeft,
  kRight,
  kMediaPlayPause,
  kSelect,
  kMenu,
  kNone
};

// The minimum velocity to generate left/right direction events from
// UIPanGestureRecognizer.
const CGFloat kMinVelocity = 100;

// Key auto-repeat timing for held Up/Down/Left/Right presses, mirroring
// standard keyboard auto-repeat: an initial delay before repeating starts,
// then a fixed interval between each subsequent repeat.
constexpr base::TimeDelta kKeyRepeatStartDelay = base::Milliseconds(500);
constexpr base::TimeDelta kKeyRepeatInterval = base::Milliseconds(50);

UIKeyboardType keyboardTypeForInputType(ui::TextInputType inputType) {
  // TODO(crbug.com/411452047): Implement textFieldShouldEndEditing to detect
  // invalid contents in the text field. When texts are inserted via a H/W
  // connected keyboard, it's still possible to insert invalid contents.
  switch (inputType) {
    case ui::TextInputType::TEXT_INPUT_TYPE_SEARCH:
      return UIKeyboardTypeWebSearch;
    case ui::TextInputType::TEXT_INPUT_TYPE_EMAIL:
      return UIKeyboardTypeEmailAddress;
    case ui::TextInputType::TEXT_INPUT_TYPE_NUMBER:
      return UIKeyboardTypeNumberPad;
    case ui::TextInputType::TEXT_INPUT_TYPE_TELEPHONE:
      return UIKeyboardTypePhonePad;
    case ui::TextInputType::TEXT_INPUT_TYPE_URL:
      return UIKeyboardTypeURL;
    default:
      return UIKeyboardTypeASCIICapable;
  }
}

RemoteButton remoteButtonFromPressType(UIPressType type) {
  RemoteButton button = kNone;
  switch (type) {
    case UIPressTypeUpArrow:
      button = kUp;
      break;
    case UIPressTypeDownArrow:
      button = kDown;
      break;
    case UIPressTypeLeftArrow:
      button = kLeft;
      break;
    case UIPressTypeRightArrow:
      button = kRight;
      break;
    case UIPressTypePlayPause:
      button = kMediaPlayPause;
      break;
    case UIPressTypeSelect:
      button = kSelect;
      break;
    case UIPressTypeMenu:
      button = kMenu;
      break;
    default:
      break;
  }
  return button;
}

// Only the directional pad buttons auto-repeat while held, matching the
// behavior of a physical Siri Remote D-pad; Select/Menu/Play-Pause are
// discrete actions.
BOOL RemoteButtonSupportsAutoRepeat(RemoteButton button) {
  switch (button) {
    case kUp:
    case kDown:
    case kLeft:
    case kRight:
      return YES;
    default:
      return NO;
  }
}

}  // namespace

@interface RenderWidgetUIView () {
#if BUILDFLAG(IS_COBALT)
  NSMutableSet<GCController*>* _gameControllers;
  CGPoint _lastSiriRemoteGamepadLocation;
  BOOL _isBeingTouched;
#endif
  // Maps a held button to the timer currently driving its auto-repeat: a
  // `base::OneShotTimer` while counting down the initial
  // `kKeyRepeatStartDelay`, replaced with a `base::RepeatingTimer` once that
  // delay elapses and the repeat proper begins (see
  // `beginRepeatingKeyForButton:`).
  // Entries are removed once the button is released or the press is
  // cancelled.
  std::map<RemoteButton,
           std::variant<std::unique_ptr<base::OneShotTimer>,
                        std::unique_ptr<base::RepeatingTimer>>>
      _keyRepeatTimers;
#if BUILDFLAG(IS_COBALT)
  // Buttons whose initial kKeyDown has already been balanced by a kKeyUp
  // when auto-repeat began (see `beginRepeatingKeyForButton:`). Every
  // following repeat is a kKeyDown/kKeyUp pair, so the kKeyUp for the
  // physical release is suppressed for these buttons.
  std::set<RemoteButton> _buttonsReleasedByKeyRepeat;
#endif
}
@end

@implementation RenderWidgetUIView

#pragma mark - Public

- (instancetype)initWithWidget:
    (base::WeakPtr<content::RenderWidgetHostViewIOS>)view {
  self = [self init];
  if (self) {
    _view = view;
    self.autoresizingMask =
        UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;

    // tvOS supports multiple types of input events from the Remote, including
    // the clickpad (touch surface), the clickpad ring (directional control),
    // and various physical buttons.
#if BUILDFLAG(IS_COBALT)
    _gameControllers = [[NSMutableSet alloc] init];
    NSNotificationCenter* notifications = [NSNotificationCenter defaultCenter];
    [notifications addObserver:self
                      selector:@selector(controllerConnected:)
                          name:GCControllerDidConnectNotification
                        object:nil];
    [notifications addObserver:self
                      selector:@selector(controllerDisconnected:)
                          name:GCControllerDidDisconnectNotification
                        object:nil];
    // Only register swipe/pan gestures when no game controller is present;
    // the controller provides its own input events.
    if (![self addExistingControllers]) {
      [self addSwipeAndPanGestureRecognizers];
    }
#else
    [self addSwipeAndPanGestureRecognizers];
#endif
  }
  return self;
}

// Contrary to iOS, on tvOS the on-screen keyboard takes the entire screen, so
// instead of showing it when an input element is focused, we require a tap to
// do it.
- (void)onUpdateTextInputState:(const ui::mojom::TextInputState&)state
                    withBounds:(CGRect)bounds {
  // Check for the visibility request and policy if VK APIs are enabled.
  if (state.vk_policy == ui::mojom::VirtualKeyboardPolicy::MANUAL) {
    // policy is manual.
    if (state.last_vk_visibility_request ==
        ui::mojom::VirtualKeyboardVisibilityRequest::SHOW) {
      [self showKeyboard:state];
    } else if (state.last_vk_visibility_request ==
               ui::mojom::VirtualKeyboardVisibilityRequest::HIDE) {
      [self hideAndDeleteKeyboard];
    }
  } else {
    bool hide = state.always_hide_ime ||
                state.mode == ui::TextInputMode::TEXT_INPUT_MODE_NONE ||
                state.type == ui::TextInputType::TEXT_INPUT_TYPE_NONE;
    if (hide) {
      [self hideAndDeleteKeyboard];
    } else if (state.show_ime_if_needed) {
      [self showKeyboard:state];
    }
  }
}

- (void)updateView:(UIScrollView*)view {
  [view addSubview:self];
  view.scrollEnabled = NO;
  // Remove all existing gestureRecognizers since the header might be reused.
  for (UIGestureRecognizer* recognizer in view.gestureRecognizers) {
    [view removeGestureRecognizer:recognizer];
  }
  [view addObserver:self
         forKeyPath:NSStringFromSelector(@selector(contentInset))
            options:NSKeyValueObservingOptionNew | NSKeyValueObservingOptionOld
            context:kObservingContext];
}

- (void)removeView {
  [self stopAllKeyRepeats];
#if BUILDFLAG(IS_COBALT)
  // Release our strong references to controllers and stop observing
  // connect/disconnect notifications. The valueChangedHandler blocks capture
  // weakSelf, so they naturally become no-ops when this view deallocates.
  [_gameControllers removeAllObjects];
  [[NSNotificationCenter defaultCenter] removeObserver:self];
#endif

  UIScrollView* view = (UIScrollView*)[self superview];
  [view removeObserver:self
            forKeyPath:NSStringFromSelector(@selector(contentInset))];
  [self removeFromSuperview];
}

#pragma mark - Private

- (void)addSwipeAndPanGestureRecognizers {
  // Create and add swipe gesture recognizers for all directions originating
  // from the clickpad buttons.
  [self addSwipeGestureRecognizerWithDirection:
            UISwipeGestureRecognizerDirectionUp];
  [self addSwipeGestureRecognizerWithDirection:
            UISwipeGestureRecognizerDirectionLeft];
  [self addSwipeGestureRecognizerWithDirection:
            UISwipeGestureRecognizerDirectionRight];
  [self addSwipeGestureRecognizerWithDirection:
            UISwipeGestureRecognizerDirectionDown];

  // Add a pan gesture recognizer to capture input from the clickpad ring,
  // which allows for continuous movement to the left or right.
  UIPanGestureRecognizer* panGesture =
      [[UIPanGestureRecognizer alloc] initWithTarget:self
                                              action:@selector(handlePan:)];
  panGesture.delegate = self;
  [self addGestureRecognizer:panGesture];

  // Only allow the pan gesture to activate if the swipe gesture fails to
  // recognize.
  for (UIGestureRecognizer* swipeGesture in self.gestureRecognizers) {
    if ([swipeGesture isKindOfClass:[UISwipeGestureRecognizer class]]) {
      [panGesture requireGestureRecognizerToFail:swipeGesture];
    }
  }
}

#if BUILDFLAG(IS_COBALT)
- (void)removeSwipeAndPanGestureRecognizers {
  NSMutableArray<UIGestureRecognizer*>* toRemove = [NSMutableArray array];
  for (UIGestureRecognizer* recognizer in self.gestureRecognizers) {
    if ([recognizer isKindOfClass:[UISwipeGestureRecognizer class]] ||
        [recognizer isKindOfClass:[UIPanGestureRecognizer class]]) {
      [toRemove addObject:recognizer];
    }
  }
  for (UIGestureRecognizer* recognizer in toRemove) {
    [self removeGestureRecognizer:recognizer];
  }
}
#endif

// Helper method to add swipe gestures for `direction`.
- (void)addSwipeGestureRecognizerWithDirection:
    (UISwipeGestureRecognizerDirection)direction {
  UISwipeGestureRecognizer* swipeGesture = [[UISwipeGestureRecognizer alloc]
      initWithTarget:self
              action:@selector(swipeGesture:)];
  swipeGesture.direction = direction;
  swipeGesture.delegate = self;
  [self addGestureRecognizer:swipeGesture];
}

- (void)swipeGesture:(UISwipeGestureRecognizer*)gestureRecognizer {
  if ([gestureRecognizer state] != UIGestureRecognizerStateEnded) {
    return;
  }

  RemoteButton button = kNone;
  switch (gestureRecognizer.direction) {
    case UISwipeGestureRecognizerDirectionLeft:
      button = kLeft;
      break;
    case UISwipeGestureRecognizerDirectionRight:
      button = kRight;
      break;
    case UISwipeGestureRecognizerDirectionUp:
      button = kUp;
      break;
    case UISwipeGestureRecognizerDirectionDown:
      button = kDown;
      break;
  }
  // Because a swipe is a discrete gesture, the system sends the associated
  // action message just once per gesture. So, kKeyDown and kKeyUp are sent to
  // blink in this method.
  [self sendKeyEventWithRemoteButton:button
                           eventType:blink::WebInputEvent::Type::kKeyDown];
  [self sendKeyEventWithRemoteButton:button
                           eventType:blink::WebInputEvent::Type::kKeyUp];
}

- (void)handlePan:(UIPanGestureRecognizer*)gesture {
  CGPoint velocity = [gesture velocityInView:self];

  // Detect left and right swipes with the velocity.
  if (gesture.state == UIGestureRecognizerStateEnded ||
      gesture.state == UIGestureRecognizerStateChanged) {
    // Use `kMinVelocity` to avoid excessive events.
    RemoteButton button = kNone;
    if (velocity.x > kMinVelocity) {
      button = kRight;
    } else if (velocity.x < -kMinVelocity) {
      button = kLeft;
    }
    [self sendKeyEventWithRemoteButton:button
                             eventType:blink::WebInputEvent::Type::kKeyDown];
    [self sendKeyEventWithRemoteButton:button
                             eventType:blink::WebInputEvent::Type::kKeyUp];
  }
}

// Handles keyboard-show logic for UIPressTypeSelect. Returns YES if the key
// event should be suppressed (keyboard was shown or will be shown).
- (BOOL)handleSelectPressWithType:(blink::WebInputEvent::Type)type {
  const ui::mojom::TextInputState* state = [self editState];
  if (type == blink::WebInputEvent::Type::kKeyDown) {
    if (state && state->mode != ui::TextInputMode::TEXT_INPUT_MODE_NONE &&
        state->type != ui::TextInputType::TEXT_INPUT_TYPE_NONE) {
      _selectWillShowKeyboard = YES;
      return YES;
    }
    _selectWillShowKeyboard = NO;
  } else if (type == blink::WebInputEvent::Type::kKeyUp) {
    if (_selectWillShowKeyboard) {
      _selectWillShowKeyboard = NO;
      if (state) {
        [self showKeyboard:*state];
      }
      return YES;
    }
  }
  return NO;
}

// Returns YES if events are handled. Otherwise, NO to allow the event
// to propagate to `super`.
- (BOOL)handlePresses:(NSSet<UIPress*>*)presses
             withType:(blink::WebInputEvent::Type)type {
  // If any of `presses` is not handled, set `needToHandleInFramework`.
  BOOL needToHandleInFramework = NO;
  for (UIPress* press in presses) {
    RemoteButton button = remoteButtonFromPressType(press.type);
    if (type == blink::WebInputEvent::Type::kKeyUp) {
      // Unconditionally release any in-flight auto-repeat as soon as the
      // physical press ends. Auto-repeat must track whether the button
      // is physically held.
      // No-op if `button` has no in-flight repeat.
#if BUILDFLAG(IS_COBALT)
      if ([self stopKeyRepeatForButton:button]) {
        // Auto-repeat has already balanced every kKeyDown for `button`.
        continue;
      }
#else
      [self stopKeyRepeatForButton:button];
#endif
    }
    if (button == kNone) {
      // Since UIPress has key information from the physical keyboard,
      // NativeWebKeyboardEvent is built with it in `sendKeyboardEvent`.
      needToHandleInFramework |= ![self sendKeyboardEvent:press eventType:type];
      continue;
    }
    if (button == kSelect && [self handleSelectPressWithType:type]) {
      continue;
    }
    needToHandleInFramework |= ![self sendKeyEventWithRemoteButton:button
                                                         eventType:type];
    if (press.type == UIPressTypeMenu) {
      // Pass `UIPressTypeMenu` to the framework to manage app suspension.
      needToHandleInFramework = YES;
    }
    if (type == blink::WebInputEvent::Type::kKeyDown &&
        RemoteButtonSupportsAutoRepeat(button)) {
      [self startKeyRepeatForButton:button];
    }
  }
  return !needToHandleInFramework;
}

- (void)startKeyRepeatForButton:(RemoteButton)button {
  if (_keyRepeatTimers.contains(button)) {
    // Already repeating (or waiting to); ignore a duplicate pressesBegan.
    return;
  }
  auto timer = std::make_unique<base::OneShotTimer>();
  __weak RenderWidgetUIView* weakSelf = self;
  timer->Start(FROM_HERE, kKeyRepeatStartDelay, base::BindOnce(^{
                 [weakSelf beginRepeatingKeyForButton:button];
               }));
  _keyRepeatTimers[button] = std::move(timer);
}

- (void)beginRepeatingKeyForButton:(RemoteButton)button {
  // Replaces the one-shot delay timer scheduled by `startKeyRepeatForButton:`
  // for this button.
#if BUILDFLAG(IS_COBALT)
  // First balance the initial kKeyDown sent from `handlePresses:` with a
  // kKeyUp, then send a kKeyDown/kKeyUp pair on each repeat tick, so the
  // sequence is `down ... up (down, up) x N` and every keydown has a keyup.
  [self sendKeyEventWithRemoteButton:button
                           eventType:blink::WebInputEvent::Type::kKeyUp];
  _buttonsReleasedByKeyRepeat.insert(button);
  auto timer = std::make_unique<base::RepeatingTimer>();
  __weak RenderWidgetUIView* weakSelf = self;
  timer->Start(
      FROM_HERE, kKeyRepeatInterval, base::BindRepeating(^{
        RenderWidgetUIView* strongSelf = weakSelf;
        if (!strongSelf) {
          return;
        }
        [strongSelf
            sendKeyEventWithRemoteButton:button
                               eventType:blink::WebInputEvent::Type::kKeyDown
                            isAutoRepeat:YES];
        [strongSelf
            sendKeyEventWithRemoteButton:button
                               eventType:blink::WebInputEvent::Type::kKeyUp
                            isAutoRepeat:YES];
      }));
#else
  auto timer = std::make_unique<base::RepeatingTimer>();
  __weak RenderWidgetUIView* weakSelf = self;
  const blink::WebInputEvent::Type type = blink::WebInputEvent::Type::kKeyDown;
  timer->Start(FROM_HERE, kKeyRepeatInterval, base::BindRepeating(^{
                 [weakSelf sendKeyEventWithRemoteButton:button
                                              eventType:type
                                           isAutoRepeat:YES];
               }));
#endif
  _keyRepeatTimers[button] = std::move(timer);
}

#if BUILDFLAG(IS_COBALT)
// Stops any in-flight auto-repeat for `button`. Returns YES if auto-repeat
// had already begun, i.e. the initial kKeyDown has already been balanced.
- (BOOL)stopKeyRepeatForButton:(RemoteButton)button {
  _keyRepeatTimers.erase(button);
  return _buttonsReleasedByKeyRepeat.erase(button) > 0;
}
#else
- (void)stopKeyRepeatForButton:(RemoteButton)button {
  _keyRepeatTimers.erase(button);
}
#endif

- (void)stopAllKeyRepeats {
  _keyRepeatTimers.clear();
#if BUILDFLAG(IS_COBALT)
  _buttonsReleasedByKeyRepeat.clear();
#endif
}

- (void)pressesBegan:(NSSet<UIPress*>*)presses
           withEvent:(UIPressesEvent*)event {
#if BUILDFLAG(IS_COBALT)
  // A button press does not implicitly cancel an in-progress gamepad touch
  // sequence, so cancel it explicitly here before dispatching the key event.
  if (_isBeingTouched) {
    [self touchCancelled];
  }
#endif
  BOOL handled = [self handlePresses:presses
                            withType:blink::WebInputEvent::Type::kKeyDown];
  if (!handled) {
    [super pressesBegan:presses withEvent:event];
  }
}

- (void)pressesEnded:(NSSet<UIPress*>*)presses
           withEvent:(UIPressesEvent*)event {
  BOOL handled = [self handlePresses:presses
                            withType:blink::WebInputEvent::Type::kKeyUp];
  if (!handled) {
    [super pressesEnded:presses withEvent:event];
  }
}

// The system calls this instead of `pressesEnded:` when a press sequence is
// interrupted (e.g. an alert or another app takes over), so it must also
// stop any in-flight auto-repeat and report the button as released.
- (void)pressesCancelled:(NSSet<UIPress*>*)presses
               withEvent:(UIPressesEvent*)event {
  BOOL handled = [self handlePresses:presses
                            withType:blink::WebInputEvent::Type::kKeyUp];
  if (!handled) {
    [super pressesCancelled:presses withEvent:event];
  }
}

// Helper method to send the keyboard event.
- (BOOL)sendKeyboardEvent:(UIPress*)press
                eventType:(blink::WebInputEvent::Type)type {
  input::NativeWebKeyboardEvent native_event =
      input::NativeWebKeyboardEvent(base::apple::OwnedUIPress(press));
  if (!blink::WebInputEvent::IsKeyboardEventType(native_event.GetType())) {
    return NO;
  }
  if (native_event.dom_code == static_cast<uint32_t>(ui::DomCode::NONE)) {
    return NO;
  }
  _view->SendKeyEvent(native_event);
  return YES;
}

// Helper method to generate WebKeyboardEvent with RemoteButton. It
// sets `isAutoRepeat` to NO for general usages.
- (BOOL)sendKeyEventWithRemoteButton:(RemoteButton)remoteButton
                           eventType:(blink::WebInputEvent::Type)type {
  return [self sendKeyEventWithRemoteButton:remoteButton
                                  eventType:type
                               isAutoRepeat:NO];
}

// Helper method to generate WebKeyboardEvent with RemoteButton.
// `isAutoRepeat` marks events synthesized while the button is held down,
// matching how physical keyboard repeat events are flagged (see
// WebKeyboardEventBuilder::Build in web_input_event_builders_mac.mm).
- (BOOL)sendKeyEventWithRemoteButton:(RemoteButton)remoteButton
                           eventType:(blink::WebInputEvent::Type)type
                        isAutoRepeat:(BOOL)isAutoRepeat {
  int modifiers = blink::WebInputEvent::kNoModifiers;
  if (isAutoRepeat) {
    modifiers |= blink::WebInputEvent::kIsAutoRepeat;
  }
  blink::WebKeyboardEvent event(type, modifiers, ui::EventTimeForNow());

  switch (remoteButton) {
    case kLeft:
      event.native_key_code = UIKeyboardHIDUsageKeyboardLeftArrow;
      event.dom_code = static_cast<int>(ui::DomCode::ARROW_LEFT);
      event.dom_key = ui::DomKey::ARROW_LEFT;
      event.windows_key_code = ui::VKEY_LEFT;
      break;
    case kRight:
      event.native_key_code = UIKeyboardHIDUsageKeyboardRightArrow;
      event.dom_code = static_cast<int>(ui::DomCode::ARROW_RIGHT);
      event.dom_key = ui::DomKey::ARROW_RIGHT;
      event.windows_key_code = ui::VKEY_RIGHT;
      break;
    case kUp:
      event.native_key_code = UIKeyboardHIDUsageKeyboardUpArrow;
      event.dom_code = static_cast<int>(ui::DomCode::ARROW_UP);
      event.dom_key = ui::DomKey::ARROW_UP;
      event.windows_key_code = ui::VKEY_UP;
      break;
    case kDown:
      event.native_key_code = UIKeyboardHIDUsageKeyboardDownArrow;
      event.dom_code = static_cast<int>(ui::DomCode::ARROW_DOWN);
      event.dom_key = ui::DomKey::ARROW_DOWN;
      event.windows_key_code = ui::VKEY_DOWN;
      break;
    case kMediaPlayPause:
      event.native_key_code = UIKeyboardHIDUsageKeyboardPause;
      event.dom_code = static_cast<int>(ui::DomCode::MEDIA_PLAY_PAUSE);
      event.dom_key = ui::DomKey::MEDIA_PLAY_PAUSE;
      event.windows_key_code = ui::VKEY_MEDIA_PLAY_PAUSE;
      break;
    case kSelect:
      event.native_key_code = UIKeyboardHIDUsageKeyboardReturnOrEnter;
      event.dom_code = static_cast<int>(ui::DomCode::ENTER);
      event.dom_key = ui::DomKey::ENTER;
      event.windows_key_code = ui::VKEY_RETURN;
      // Copied from components/input/web_input_event_builders_mac.mm's
      // WebKeyboardEventBuilder::Build().
      // This is necessary due to way some HTML elements process keyboard
      // activation (e.g. blink::HTMLElement::HandleKeyboardActivation()).
      event.text[0] = '\r';
      event.unmodified_text[0] = '\r';
      break;
    case kMenu:
      // Refer to https://support.apple.com/en-us/102337.
      // The menu button works to return to the previous screen.
      event.native_key_code = UIKeyboardHIDUsageKeyboardEscape;
      event.dom_code = static_cast<int>(ui::DomCode::ESCAPE);
      event.dom_key = ui::DomKey::ESCAPE;
      event.windows_key_code = ui::VKEY_ESCAPE;
      break;
    case kNone:
      return NO;
  }

  _view->SendKeyEvent(
      input::NativeWebKeyboardEvent(event, _view->GetNativeView()));
  return YES;
}

- (void)showKeyboard:(const ui::mojom::TextInputState&)state {
  if (_textFieldForAllTextInput) {
    return;
  }

  _textFieldForAllTextInput = [[UITextField alloc] init];
  _textFieldForAllTextInput.delegate = self;
  _textFieldForAllTextInput.keyboardType = keyboardTypeForInputType(state.type);
  if (state.value.has_value()) {
    _textFieldForAllTextInput.text =
        base::SysUTF16ToNSString(state.value.value());
  }
  if (state.type == ui::TextInputType::TEXT_INPUT_TYPE_PASSWORD) {
    _textFieldForAllTextInput.secureTextEntry = YES;
    // state.value.value() contains "\u2022" characters instead of actual text,
    // so it makes more sense to just start with an empty field to avoid the
    // case of a bogus value being set and used if the user just presses "done"
    // on the on-screen keyboard.
    _textFieldForAllTextInput.text = nil;
  }

  [self addSubview:_textFieldForAllTextInput];
  [_textFieldForAllTextInput becomeFirstResponder];
}

- (void)hideAndDeleteKeyboard {
  [_textFieldForAllTextInput removeFromSuperview];
  _textFieldForAllTextInput = nil;
}

- (const ui::mojom::TextInputState*)editState {
  if (!_view || !_view->GetTextInputManager()) {
    return nil;
  }
  return _view->GetTextInputManager()->GetTextInputState();
}

#pragma mark - CALayerFrameSinkProvider

- (ui::CALayerFrameSink*)frameSink {
  return _view.get();
}

#pragma mark - NSObject

- (NSArray*)accessibilityElements {
  ui::BrowserAccessibilityManager* manager =
      _view->host()->GetRootBrowserAccessibilityManager();
  if (manager) {
    id root =
        manager->GetBrowserAccessibilityRoot()->GetNativeViewAccessible().Get();
    if (root) {
      return @[ root ];
    }
  }
  return nil;
}

- (void)observeValueForKeyPath:(NSString*)keyPath
                      ofObject:(id)object
                        change:(NSDictionary*)change
                       context:(void*)context {
  CHECK(_view);
  if (context == kObservingContext) {
    _view->ContentInsetChanged();
  } else {
    [super observeValueForKeyPath:keyPath
                         ofObject:object
                           change:change
                          context:context];
  }
}

#pragma mark - UIAccessibilityElement

- (BOOL)isAccessibilityElement {
  return NO;
}

- (CGRect)accessibilityFrame {
  return CGRectZero;
}

#pragma mark - UIResponder

- (BOOL)canBecomeFirstResponder {
  return YES;
}

- (BOOL)isFirstResponder {
  return
      [super isFirstResponder] || [_textFieldForAllTextInput isFirstResponder];
}

- (BOOL)becomeFirstResponder {
  CHECK(_view);
  const BOOL result = [super becomeFirstResponder];
  const BOOL keyboard_is_hidden =
      !_textFieldForAllTextInput || [_textFieldForAllTextInput isHidden];
  if (keyboard_is_hidden &&
      (result || _view->CanBecomeFirstResponderForTesting())) {
    _view->OnFirstResponderChanged();
  }
#if BUILDFLAG(IS_COBALT)
  if (result) {
    // Re-register gamepad handlers in case another UIView had overwritten them.
    // Clear first so startListeningToInputForController: doesn't skip already-
    // known controllers.
    [_gameControllers removeAllObjects];
    BOOL hasControllers = [self addExistingControllers];
    // Sync gesture state: gestures are mutually exclusive with controller
    // input.
    [self removeSwipeAndPanGestureRecognizers];
    if (!hasControllers) {
      [self addSwipeAndPanGestureRecognizers];
    }
  }
#endif
  return result;
}

- (BOOL)resignFirstResponder {
  const BOOL result = [super resignFirstResponder];
  const BOOL keyboard_is_hidden =
      !_textFieldForAllTextInput || [_textFieldForAllTextInput isHidden];
  if (_view && keyboard_is_hidden &&
      (result || _view->CanResignFirstResponderForTesting())) {
    _view->OnFirstResponderChanged();
  }
  return result;
}

#pragma mark - UITextFieldDelegate

- (void)textFieldDidEndEditing:(UITextField*)textField
                        reason:(UITextFieldDidEndEditingReason)reason {
  CHECK_EQ(textField, _textFieldForAllTextInput);
  if (reason == UITextFieldDidEndEditingReasonCommitted) {
    const ui::mojom::TextInputState* state = [self editState];
    const gfx::Range range = state ? gfx::Range(0, state->selection.GetMax())
                                   : gfx::Range::InvalidRange();
    _view->ImeCommitText(base::SysNSStringToUTF16(textField.text), range, 0);
  }

  [self hideAndDeleteKeyboard];
}

#if BUILDFLAG(IS_COBALT)
#pragma mark - Controller Connect/Disconnect Notifications

- (void)controllerConnected:(NSNotification*)notification {
  GCController* controller = (GCController*)notification.object;
  [self startListeningToInputForController:controller];
  if (_gameControllers.count == 1) {
    // First controller connected — remove gestures so the controller drives
    // input.
    [self removeSwipeAndPanGestureRecognizers];
  }
}

- (void)controllerDisconnected:(NSNotification*)notification {
  GCController* controller = (GCController*)notification.object;
  [self stopListeningToInputForController:controller];
  if (_gameControllers.count == 0) {
    // Last controller gone — restore gesture-based input.
    [self addSwipeAndPanGestureRecognizers];
  }
}

#pragma mark - Controller Connect/Disconnect

// Adds controllers that are already connected to the system.
// Returns YES if at least one controller was registered.
- (BOOL)addExistingControllers {
  NSArray<GCController*>* controllers = [GCController controllers];
  for (GCController* controller in controllers) {
    [self startListeningToInputForController:controller];
  }
  return _gameControllers.count > 0;
}

// Starts listening to inputs from the given controller.
// `controller` is the controller to start listening for input events.
- (void)startListeningToInputForController:(GCController*)controller {
  // For now, GCMicroGamepad from the siri remote is only handled.
  if (!controller.microGamepad) {
    return;
  }

  if ([_gameControllers containsObject:controller]) {
    return;
  }

  [_gameControllers addObject:controller];
  [self addDpadHandler:controller];
}

// Stops listening to inputs from the given controller.
- (void)stopListeningToInputForController:(GCController*)controller {
  [_gameControllers removeObject:controller];
  // Reset touch state so a reconnected controller starts fresh.
  _isBeingTouched = NO;
}

- (void)addDpadHandler:(GCController*)controller {
  if (controller.extendedGamepad) {
    // Only handle Siri remotes here.
    return;
  }

  GCMicroGamepad* siriRemoteGamepad = controller.microGamepad;
  siriRemoteGamepad.reportsAbsoluteDpadValues = YES;
  // Ensure the handler runs on the main queue so that base::WeakPtr (_view) is
  // accessed on the same sequence it was created on.
  controller.handlerQueue = dispatch_get_main_queue();
  __weak RenderWidgetUIView* weakSelf = self;
  siriRemoteGamepad.valueChangedHandler =
      ^(GCMicroGamepad* gamepad, GCControllerElement* element) {
        RenderWidgetUIView* strongSelf = weakSelf;
        if (!strongSelf || !strongSelf.isFocused || element != gamepad.dpad) {
          return;
        }
        GCControllerDirectionPad* dpad = gamepad.dpad;
        // This follows the way of how Kabuki currently works.
        // TODO(532457474): Use a more standardized approach.
        CGPoint newLocation = CGPointMake(dpad.xAxis.value, -dpad.yAxis.value);
        BOOL isBeingTouched = dpad.up.pressed || dpad.down.pressed ||
                              dpad.left.pressed || dpad.right.pressed;
        if (!strongSelf->_isBeingTouched && isBeingTouched) {
          // If the dpad has gone from not being touched, to being touched,
          // report a touch down.
          [strongSelf touchAtPosition:newLocation
                            eventType:blink::WebInputEvent::Type::kTouchStart];
        } else if (isBeingTouched) {
          [strongSelf touchAtPosition:newLocation
                            eventType:blink::WebInputEvent::Type::kTouchMove];
        } else {
          // No longer being touched, report a touch up.
          [strongSelf touchAtPosition:strongSelf->_lastSiriRemoteGamepadLocation
                            eventType:blink::WebInputEvent::Type::kTouchEnd];
        }
        strongSelf->_lastSiriRemoteGamepadLocation = newLocation;
        strongSelf->_isBeingTouched = isBeingTouched;
      };
}

- (void)touchAtPosition:(CGPoint)position
              eventType:(blink::WebInputEvent::Type)type {
  if (!_view) {
    return;
  }
  _view->OnTouchEvent(
      input::WebTouchEventBuilder::BuildFromGamepadData(type, position));
}

- (void)touchCancelled {
  [self touchAtPosition:_lastSiriRemoteGamepadLocation
              eventType:blink::WebInputEvent::Type::kTouchCancel];
  _isBeingTouched = NO;
  _lastSiriRemoteGamepadLocation = CGPointMake(0, 0);
}
#endif

#pragma mark - UIGestureRecognizerDelegate

- (BOOL)gestureRecognizer:(UIGestureRecognizer*)gestureRecognizer
    shouldRecognizeSimultaneouslyWithGestureRecognizer:
        (UIGestureRecognizer*)otherGestureRecognizer {
  return YES;
}

#pragma mark - UIView

- (BOOL)canBecomeFocused {
  return YES;
}

- (void)layoutSubviews {
  CHECK(_view);
  [super layoutSubviews];
  _view->UpdateScreenInfo();

  // TODO(dtapuska): This isn't correct, we need to figure out when the window
  // gains/loses focus.
  _view->SetActive(true);
}

@end
