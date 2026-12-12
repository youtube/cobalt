# Cobalt Deep Link Placebo Target

A test-only Android app that acts as a fake ("placebo") destination for
Cobalt's outbound deep links (web-to-app links such as `intent://`,
`market://` and custom schemes). It lets end-to-end tests check what a real,
separately installed app actually receives when the web app opens a deep link,
instead of only checking what Cobalt tried to launch.

It is never part of the Cobalt APK and never ships.

*   GN target: `//cobalt/android/testing/deep_link_placebo_target:cobalt_deep_link_placebo_target_apk`
*   APK: `CobaltDeepLinkPlaceboTarget.apk`
*   Package: `dev.cobalt.deeplinkplacebotarget`
*   Used by: `cobalt/browser/android/outbound_deep_link_browsertest.cc`
    (`OutboundDeepLinkPlacebo*` tests in `cobalt_browsertests`, Android TV
    builds only)

## How it works

Each activity records the intent it was started with and calls `finish()`
right away, so Cobalt returns to the foreground. Recorded intents are kept in
memory and exposed through an exported `ContentProvider`
(`content://dev.cobalt.deeplinkplacebotarget.received`). The tests read it
through `OutboundDeepLinkTestHelper.java` and clear it before each test.

Each row has: activity, action, data, categories, flags, whether a selector
was present, extras (as `key:Type=value`), referrer and MIME type.

## Activities

| Activity            | Reachable from the web? | Intent filters                                                                 | Used to check                                                   |
| ------------------- | ----------------------- | ------------------------------------------------------------------------------ | --------------------------------------------------------------- |
| `BrowsableActivity` | Yes (BROWSABLE)         | `cobalt-placebo:`, `https://placebo.cobalt.test`, custom action and category, `cobalt-placebo-typed:` with `text/plain` | The happy path and what the app receives                       |
| `InternalActivity`  | No (not BROWSABLE)      | `cobalt-placebo-internal:`                                                     | Web content can't reach non-browsable activities, incl. via `component=` or `SEL;` |
| `ProtectedActivity` | Yes, but always fails   | `cobalt-placebo-protected:`, needs a signature permission nobody else holds    | An installed app that fails to launch (not the same as a missing app) |

## Running

The app is listed in `additional_apks` of `cobalt_browsertests`, so the
generated test runner installs it (over adb) automatically:

```sh
autoninja -C out/android-arm_devel cobalt_browsertests
out/android-arm_devel/bin/run_cobalt_browsertests -d <device> \
    --gtest_filter='OutboundDeepLink*'
```

This needs a device that allows adb installs (lab or CI devices). It can't run
on certification or retail devices. Harnesses that don't use the generated
runner must install `CobaltDeepLinkPlaceboTarget.apk` themselves. If it is
missing, the placebo tests fail fast with an explicit message.
