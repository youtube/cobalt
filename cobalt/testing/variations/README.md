# Cobalt Field Trial Testing Configuration

This directory contains `fieldtrial_testing_config.json`, Cobalt's counterpart
of Chromium's field trial testing config. For each study it lists the
experiment that Cobalt applies locally, so that experiment features and params
can be exercised without a Finch experiment config persisted on the device.

Cobalt builds compile this file in instead of
`//testing/variations/fieldtrial_testing_config.json` (see
`//components/variations/field_trial_config/BUILD.gn`). The file format is the
same as upstream's and is documented in
[`//testing/variations/README.md`](/testing/variations/README.md).

## When the Config Is Applied

| Build type   | Config compiled in | Applied                      |
| ------------ | ------------------ | ---------------------------- |
| debug, devel | Yes                | By default                   |
| qa           | Yes                | Only when explicitly enabled |
| gold         | No                 | Never                        |

The following switches control it:

*   `--enable-field-trial-config`, or
    `--enable-benchmarking=enable-field-trial-config`: apply the config. This
    is required on qa builds and takes precedence over the two switches below.
    Neither has an effect on gold builds, because the config is not part of
    the binary; `--enable-field-trial-config` logs a warning there.
*   `--disable-field-trial-config`: do not apply the config on debug and devel
    builds.
*   `--variations-server-url=<url>`: has the same effect as
    `--disable-field-trial-config`.

When the config is applied, Cobalt does not load the persisted Finch experiment
config for that run.

> Note: An experiment that enables or disables a feature which is explicitly
> overridden, for example with `--enable-features` or `--disable-features`, is
> skipped.

## Cobalt-Specific Notes on the Format

*   `platforms` is matched against the platform Cobalt is built for, as
    reported by `variations::ClientFilterableState::GetCurrentPlatform()`:
    `android` for Android TV, `ios` for tvOS and `linux` for Linux.
*   Do not set `form_factors`. Cobalt applies the config with the `TV` form
    factor, which the config converter does not accept as a value, so a study
    configuration that lists form factors is never applied.
*   As upstream, only the first experiment of a study configuration is used.

## Adding or Updating a Study

Every study that is rolled out through Finch should have an entry in this
file, so that the experiment can be exercised on developer and qa builds. The
study name, features and params should match the server-side configuration.

After editing the file, format it with the upstream tool, which rewrites the
file in place:

```shell
python3 testing/variations/PRESUBMIT.py cobalt/testing/variations/fieldtrial_testing_config.json
```

`CobaltFinchTestLaunch` is used by
`CobaltContentBrowserClientFieldTrialConfigTest` in
`//cobalt/browser/cobalt_content_browser_client_unittest.cc`. Update those
tests when changing that entry.
