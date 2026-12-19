# SbPlayer Endurance Test

`SbPlayerEnduranceTest.DISABLED_CreateDestroy` in `player_endurance_test.cc`
creates and destroys an `SbPlayer` many times and records how each player
fared. It uses only the public Starboard `SbPlayer` API, so it runs on any
platform that builds the Starboard benchmarks.

The benchmarks next to it (`player_benchmarks`) measure how fast one operation
is. This test is for what shows only over many players: a player that
sometimes fails to start, a call that sometimes never returns, and memory that
grows.

The test is disabled by default and is not run automatically, because it needs
options on the command line and can run for hours.

## What the Test Does

Before the first iteration, the test loads the audio and video `.dmp` files
into memory, so that no iteration reads a file.

In each iteration, the test:

1. Sleeps for `--endurance_gap_ms`, except before the first iteration.
2. Calls `SbPlayerCreate` and waits for `kSbPlayerStateInitialized`.
3. Seeks to the start and writes audio and video samples as the player asks
   for them, until the player reports `kSbPlayerStatePresenting`.
4. Calls `SbPlayerDestroy`.
5. Writes one row to the CSV file.

A failed iteration is recorded and the loop goes on, so that failures that
happen now and then can be counted over a long run. The test fails at the end
if any iteration did not end with the status `ok`.

Every wait for a player callback is limited to 5 s. The `SbPlayer` calls
themselves cannot be interrupted, so a watchdog reports a step that does not
return within `--endurance_hang_timeout_ms`: it writes a row with the status
`<step>_hung` at once, while the step is still stuck. If the step returns
later, the player is destroyed, which is watched in the same way. The full
row of the iteration is then written with the status of the first step that
hung, and the test stops. An iteration with a hung step therefore has more
than one row.

## Build

`player_endurance_tests` is built wherever the Starboard benchmarks are
enabled, for example:

```bash
cobalt/build/gn.py -p android-arm -c qa
autoninja -C out/android-arm_qa player_endurance_tests
```

The target depends on `//starboard/shared/starboard/player:player_test_data`,
so the build downloads the `.dmp` clips listed in
`starboard/shared/starboard/player/testdata/sha1_files.gni`.

## Run

On Android, the generated wrapper installs the test and pushes the clips:

```bash
out/android-arm_qa/bin/run_player_endurance_tests -d <SERIAL> \
  -t 3600 \
  --gtest_also_run_disabled_tests \
  --gtest_filter=SbPlayerEnduranceTest.DISABLED_CreateDestroy \
  -- \
  --endurance_iterations=100 \
  --endurance_csv=/sdcard/Download/endurance.csv
```

On Linux:

```bash
out/linux-x64x11_devel/player_endurance_tests \
  --gtest_also_run_disabled_tests \
  --gtest_filter=SbPlayerEnduranceTest.DISABLED_CreateDestroy \
  --endurance_iterations=100 \
  --endurance_csv=/tmp/endurance.csv
```

## Options

| Flag | Default | Meaning |
| :--- | :--- | :--- |
| `--endurance_csv` | required | Absolute path of the results file. |
| `--endurance_iterations` | `20` | Number of players to create and destroy. |
| `--endurance_gap_ms` | `0` | Pause between destroying a player and creating the next. |
| `--endurance_video` | `vertical_1080p_24_fps_399_av1.dmp` | Comma-separated `.dmp` files. Iteration `i` uses entry `i` modulo the length of the list. |
| `--endurance_audio` | `beneath_the_canopy_aac_stereo.dmp` | A `.dmp` file. `none` or an empty value creates players without audio. |
| `--endurance_output_mode` | `punch_out` | `punch_out` or `decode_to_texture`. |
| `--endurance_hang_timeout_ms` | `30000` | How long a step may take before it is reported as hung. |

An unknown, malformed or repeated `--endurance_*` flag fails the test before
the first iteration.

## Results File

The file starts with lines of the form `# name: value` that describe the run,
followed by a header line and one row per iteration. A field is empty if the
value was not measured, for example because the iteration failed earlier.

| Column | Meaning |
| :--- | :--- |
| `iteration` | Index of the iteration, from 0. |
| `start_time`, `start_epoch_ms`, `end_epoch_ms` | When the iteration started (local time, and milliseconds since the Unix epoch) and ended. |
| `video` | The video file of the iteration. |
| `gap_ms` | From the end of the previous iteration, which is the return of its `SbPlayerDestroy` if it had a player, to the start of `SbPlayerCreate`. |
| `create_ms` | Duration of `SbPlayerCreate`. |
| `create_to_initialized_ms`, `create_to_presenting_ms` | From the start of `SbPlayerCreate` to the player status callback. |
| `destroy_ms` | Duration of `SbPlayerDestroy`. |
| `status` | How the iteration ended; see below. |
| `error_code`, `error_message` | The first error the player reported through its error callback. |
| `startup_wall_ms`, `startup_cpu_ms` | Wall time, and CPU time of the whole process, from before `SbPlayerCreate` until the test saw the player present. |
| `rss_kb`, `rss_peak_kb` | Resident memory of the process after the player was destroyed, and its peak since the process started. Empty where `/proc/self/status` does not exist. |

| Status | Meaning |
| :--- | :--- |
| `ok` | The player presented and was destroyed. |
| `output_mode_not_supported` | The platform does not support the output mode for these files; no player was created. |
| `create_failed` | `SbPlayerCreate` returned an invalid player. |
| `initialize_failed` | The player did not reach `kSbPlayerStateInitialized`. |
| `presenting_failed` | The player did not reach `kSbPlayerStatePresenting`. |
| `error` | Every step succeeded, but the player reported an error. |
| `create_hung`, `presenting_hung`, `destroy_hung` | The step did not return within the hang timeout. |

## Notes for Android

- **Time limit:** the wrapper stops a test after 120 s unless `-t <seconds>`
  gives it longer.
- **Results path:** use a path that the test app can write, such as
  `/sdcard/Download/endurance.csv`, and fetch the file with `adb pull`.
- **Keep the display awake:** while a screensaver shows or the device sleeps,
  the test activity has no video surface, and players in `punch_out` mode
  fail.
- **Test APK:** running `player_endurance_tests` installs its
  `org.chromium.native_test` APK, replacing any APK with that package name on
  the device.
