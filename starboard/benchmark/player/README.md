# SbPlayer Create/Destroy Endurance Harness

`SbPlayerEnduranceTest.DISABLED_CreateDestroy` (`player_endurance_test.cc`) is a
platform-agnostic stress test of the public Starboard `SbPlayer` API. Everything
below the `SbPlayer` API is treated as a black box.

This directory holds the test only. The host tools that drive it on an Android
device over `adb`, collect a diagnostic bundle per run and summarize the bundles
are maintained outside this repository.

## What the Test Does

Before the first iteration, the test loads the requested `.dmp` audio and video
sample streams into memory so file I/O does not occur inside timed iterations.
By default only one `SbPlayer` exists at a time: each player is destroyed
before the next is created. `--endurance_concurrent_mode` and
`--endurance_overlap_ms` keep a second player alive.

On each iteration `i` (`0 .. iterations - 1`):

1. If `i > 0` and `--endurance_gap_ms > 0`, sleeps for the requested gap.
2. Calls `SbPlayerCreate` (rotating across comma-separated `--endurance_video`
   clips via `i % count`) and waits for `kSbPlayerStateInitialized`.
3. Feeds audio and video samples (`SbPlayerWriteSamples` /
   `SbPlayerWriteEndOfStream`) until the player reports
   `kSbPlayerStatePresenting`.
4. If `--endurance_seeks > 0`, calls `SbPlayerSeek` that many times across
   spread-out clip positions, feeding samples back to `kSbPlayerStatePresenting`
   after each seek.
5. If `--endurance_playback_ms > 0`, keeps feeding samples and lets the player
   play for that much wall time (see
   [The Playback Phase](#the-playback-phase)).
6. Calls `SbPlayerDestroy`.

Each iteration also records the CPU time the test process consumed and its
resident memory.

Failed iterations are recorded to CSV and the loop continues so intermittent
failures can be counted over long runs. Waits on `SbPlayer` callbacks are
bounded. Because blocking `SbPlayer` calls cannot be interrupted, a watchdog
thread monitors `create`, `presenting`, `seek`, `playback`, and `destroy`
against `--endurance_hang_timeout_ms` (default `30000` ms): if a step exceeds
the timeout, an interim `*_hung` row is flushed immediately, and if the call
later returns, the final row for that iteration is written and the test stops.
The playback phase is made of many short calls, so its timeout applies to each
round of its feed loop (at most 50 ms apart while the player responds) rather
than to the whole phase.

### The Playback Phase

With `--endurance_playback_ms=N` (default `0`, which skips the phase), each
iteration plays for `N` ms of wall time after the player presents and after any
seeks, starting from wherever the last seek left the player:

- Samples are written whenever the player asks for them, and end of stream is
  written when a stream runs out, as during preroll.
- The test clips are about 10 s long. When the media time reaches the clip
  duration (the shorter of the audio and video streams), or the player reports
  `kSbPlayerStateEndOfStream`, the test seeks to `0`, feeds the player until it
  presents again, and carries on. Each such restart is counted in
  `playback_loops`, and its time is part of the phase. In
  `--endurance_color_mode=abr_bt709_bt601` these seeks alternate the color
  metadata like the `--endurance_seeks` seeks do.
- A restart is a seek, and what a seek costs depends on the player. Where the
  player destroys and recreates its decoders on a seek (the Android player
  does unless `Media.EnableFlushDuringSeek` is on, which is the default only
  from API level 34), every restart creates new codecs: a 120 s phase on a
  10 s clip then contains about a dozen codec creations per iteration, and the
  media time played falls short of the wall time by the time they take (0.946
  of it in one such run). Looped playback is therefore not the same workload
  on every device or configuration. The summary's "Codec Creations by Phase"
  table shows how many creations fell inside the playback phase per restart;
  compare playback metrics only between runs where that number is the same.
- A player error ends the phase and gives the iteration the status
  `playback_error` (with `error_code` and `error_message`).
- The iteration gets the status `playback_stalled` if, for 5 s, the media time
  does not advance, or the player makes no decoder or player status callback
  while a stream that still has samples to come is written less than 2 s ahead
  of the media time, or a restart does not present without samples being
  requested. The second check exists because the player extrapolates the media
  time between its own updates, so the media time keeps advancing when the
  player has stopped working. Silence only counts while the player is short
  of samples because a healthy player that holds many samples ahead asks for
  nothing for a long time (the Android video decoder accepts 512). This
  leaves two gaps: a player that stops working while it holds samples ahead
  is noticed only once the media time has caught up to within 2 s of what
  was written, plus 5 s; and once all samples of a pass are written (on
  Android the video decoder takes a whole test clip at once), it is noticed
  only at the next restart, when it fails to present, that is up to one clip
  length plus 5 s later.
- If the clip ends just as the phase's time is up, no restart is made.

Without the option the test behaves as before, apart from the appended CSV
columns.

## Build `player_endurance_tests` and Test Clips

Configure a checkout for the target (for example `out/android-arm_qa`) and
build `player_endurance_tests` from the repository root:

```bash
cobalt/build/gn.py -p android-arm -c qa
autoninja -C out/android-arm_qa player_endurance_tests
```

`player_endurance_tests` depends on
`//starboard/shared/starboard/player:player_test_data`. During the build,
`starboard/tools/download_from_gcs.py` automatically downloads the `.dmp` clips
listed in `starboard/shared/starboard/player/testdata/sha1_files.gni` into the
build output test data directory. The generated
`out/android-arm_qa/bin/run_player_endurance_tests` wrapper pushes those `.dmp` files
to the device automatically.

## Run the Test

On Linux, without an Android device:

```bash
autoninja -C out/linux-x64x11_devel player_endurance_tests
./out/linux-x64x11_devel/player_endurance_tests \
  --gtest_also_run_disabled_tests \
  --gtest_filter=SbPlayerEnduranceTest.DISABLED_CreateDestroy \
  --endurance_iterations=10 \
  --endurance_csv=/tmp/player_endurance_smoke.csv
```

On Android, through the generated wrapper:

```bash
out/android-arm_qa/bin/run_player_endurance_tests -d <SERIAL> \
  --gtest_also_run_disabled_tests \
  --gtest_filter=SbPlayerEnduranceTest.DISABLED_CreateDestroy \
  -- \
  --endurance_iterations=10 \
  --endurance_csv=/sdcard/Download/endurance.csv
```

The test writes one CSV row per iteration to `--endurance_csv`, with the
timings and the status of that player. The other options are the
`--endurance_*` switches of `player_endurance_test.cc`: the clips (`--endurance_video`,
`--endurance_audio`), the playback phase (`--endurance_playback_ms`,
`--endurance_seeks`), the feed model (`--endurance_feed_*`), the stress modes
(`--endurance_abort_*`, `--endurance_overlap_ms`, `--endurance_concurrent_mode`,
`--endurance_switch_*`, `--endurance_cpu_*`, `--endurance_memory_ballast_mb`,
`--endurance_start_trigger`) and the Starboard features to enable
(`--endurance_experimental_features`).

## Operational Notes

- **Result path on Android:** pass an absolute writable path such as
  `--endurance_csv=/sdcard/Download/endurance.csv`.
- **Keep the display awake:** while a screensaver shows or the device sleeps,
  the test activity has no video surface and every iteration gets the status
  `surface_lost`. The test does not count that status as a failure, so check
  the status column of the CSV file.
- **Test APK replacement:** Running `player_endurance_tests` on Android installs its
  `org.chromium.native_test` APK, replacing any APK with that package name
  already installed on the device.
