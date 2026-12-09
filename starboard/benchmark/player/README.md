# SbPlayer Create/Destroy Endurance Harness

`SbPlayerEnduranceTest.DISABLED_CreateDestroy` (`player_endurance_test.cc`) is a
platform-agnostic stress test of the public Starboard `SbPlayer` API. Everything
below the `SbPlayer` API is treated as a black box.

`run_android_endurance.py` and `run_android_endurance_matrix.py` are
Android-specific host scripts for running the test on a target device over `adb`
and collecting self-contained diagnostic bundles for triage.
`summarize_endurance.py` summarizes collected bundle directories into JSON and
Markdown reports.

## What the Test Does

Before the first iteration, the test loads the requested `.dmp` audio and video
sample streams into memory so file I/O does not occur inside timed iterations.
Only one `SbPlayer` exists at a time: each player is destroyed before the next
is created.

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
resident memory (see
[CPU, Memory, and Playback Columns](#cpu-memory-and-playback-columns)).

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

## Step 1: Prerequisites and Device Setup

1. Configure a Cobalt checkout for your target Android ABI (for example,
   `out/android-arm_qa` or `out/android-arm64_qa`):

   ```bash
   cobalt/build/gn.py -p android-arm -c qa
   ```

2. Verify `python3` and `adb` are available on the host, and confirm the target
   Android TV / device is online and authorized:

   ```bash
   adb -s <SERIAL> get-state
   # Expected output: device
   ```

3. Prepare the device for unattended runs:
   - Keep HDMI output / display awake (disable sleep timers, screensavers, and
     auto-standby) so surface destruction does not interrupt `punch_out` runs.
     While the screensaver shows or the device sleeps, the test activity has no
     video surface and every iteration fails with `create_failed`.
     `run_android_endurance.py` guards against this without changing any
     device setting, with `KEYCODE_WAKEUP` as the only key it sends:
     - Before the run it reads `mWakefulness` from `dumpsys power`, sends one
       `KEYCODE_WAKEUP` whatever the state, and waits up to 10 s until two
       checks a second apart both find the device `Awake` with a resumed
       activity (from `dumpsys activity activities`) that is not the
       screensaver's; at least one of the two must actually have read the
       resumed activity. Where it cannot be read at all, three checks that
       find the device `Awake` are accepted instead and the manifest says so
       (`resumed_activity_readable`). If neither happens it sends a second
       wakeup, and stops with a `setup_error` if that fails too. This step
       is the one that matters: it takes the device out of the screensaver.
     - During the run it sends `KEYCODE_WAKEUP` when the runner starts and
       then every `--keep-awake-interval-sec` seconds, reading and recording
       the wakefulness before each one. This is a best effort and a
       detector, not a guarantee: on one Android 12 TV the key event did not
       count as user activity while the device was awake (its
       `lastUserActivityTime` in `dumpsys power` did not move for an hour of
       key events every 240 s), so it does not hold off the screensaver
       timeout there. That device stayed awake during the test for another
       reason (its `lastUserActivityTimeNoChangeLights` kept being
       refreshed while the test ran; by what was not established). If a
       device does fall asleep, the next key event wakes it, and the
       wakefulness read before it flags the bundle
       (`wakefulness.device_not_awake`), so the iterations that failed
       meanwhile do not pass as a failure pattern.
     - Each of these steps is logged to stdout and `runner.log`.

     Do not rely on the key events alone on a new device: check
     `wakefulness` in the manifest of a first long run, which records both
     activity times before and after it. On some devices every wakeup also
     raises the CPU frequency for a couple of seconds, so keep the interval
     long and identical in the runs you compare.
   - Give the device exclusively to the test during execution. Pass
     `--stop-package <pkg>` if another media app may hold foreground or hardware
     decoders beforehand.

## Step 2: Build `player_benchmarks` and Test Clips

Build `player_benchmarks` from the repository root:

```bash
autoninja -C out/android-arm_qa player_benchmarks
```

`player_benchmarks` depends on
`//starboard/shared/starboard/player:player_test_data`. During the build,
`starboard/tools/download_from_gcs.py` automatically downloads the `.dmp` clips
listed in `starboard/shared/starboard/player/testdata/sha1_files.gni` into the
build output test data directory. The generated
`out/android-arm_qa/bin/run_player_benchmarks` wrapper pushes those `.dmp` files
to the device automatically.

For local Linux smoke testing without an Android device:

```bash
autoninja -C out/linux-x64x11_devel player_benchmarks
./out/linux-x64x11_devel/player_benchmarks \
  --gtest_also_run_disabled_tests \
  --gtest_filter=SbPlayerEnduranceTest.DISABLED_CreateDestroy \
  --endurance_iterations=10 \
  --endurance_csv=/tmp/player_endurance_smoke.csv
```

## Step 3: Reproduce a Single Endurance Cell

Use `run_android_endurance.py` to run one endurance cell on Android and collect
a diagnostic bundle:

```bash
python3 starboard/benchmark/player/run_android_endurance.py \
  -d <SERIAL> \
  --runner out/android-arm_qa/bin/run_player_benchmarks \
  --bundle-dir /tmp/endurance_single \
  --iterations 1000 \
  --video vertical_1080p_24_fps_399_av1.dmp \
  --audio beneath_the_canopy_aac_stereo.dmp
```

Key options:

- `--gap-ms <int>`: sleep duration in ms between `SbPlayerDestroy` and the next
  `SbPlayerCreate` (default: `0`).
- `--seeks <int>`: seeks per iteration before teardown (default: `0`).
- `--playback-ms <int>`: wall time in ms to play each player before teardown,
  looping the clip (default: `0`, no playback phase). The automatic runner
  timeout allows for it.
- `--keep-awake-interval-sec <float>`: interval between the `KEYCODE_WAKEUP`
  key events sent during the run (default: `240`; `0` disables them, not the
  wakeup and check before the run). `run_android_endurance_matrix.py` takes
  this option and `--proc-sample-interval-sec` too and passes them to every
  cell.
- `--proc-sample-interval-sec <float>`: interval between out-of-process samples
  of the codec service processes and system memory (default: `5`; `0` disables;
  see [Out-of-Process Samples](#out-of-process-samples)).
- `--output-mode {punch_out,decode_to_texture}`: `SbPlayer` output mode
  (default: `punch_out`).
- `--color-mode {default,hdr10,bt601,abr_bt709_bt601}`: overrides container and
  sample `SbMediaColorMetadata` so color-space and HDR transitions can be
  exercised deterministically using standard SDR `.dmp` clips:
  - `default`: keeps the `.dmp` clip's native color metadata (`BT.709` SDR).
  - `hdr10`: stamps `BT.2020` / `SMPTE ST 2084 (PQ)` (`max_cll=1000`,
    `max_fall=200`) on `SbPlayerCreationParam` and video samples.
  - `bt601`: stamps `SMPTE 170M` (`BT.601` limited-range SDR) on
    `SbPlayerCreationParam` and video samples.
  - `abr_bt709_bt601`: starts each player at `BT.709` and alternates video
    sample metadata between `BT.601` and `BT.709` across successive seeks
    (`--seeks > 0`), reproducing `1080p BT.709 <-> 480p BT.601` ABR switches.
- `--experimental-features <Key=int,...>`: comma-separated Starboard
  experimental feature overrides applied to every created player (for example,
  `Media.EnableFlushDuringSeek=1`). Run each feature configuration in its own
  process invocation.
- `--snapshot-every <N>` / `--anomaly-ms <ms>`: periodic `dumpsys` capture
  every `N` iterations, and capture on failed iterations or when
  `create_to_presenting_ms`, `seek_max_ms`, or `destroy_ms` reaches the
  threshold. The package `meminfo` of the periodic capture needs the test
  process, which exits after the last row, so the capture that falls on the
  last row leaves it out. Instead one more package `meminfo` is taken while
  the test still runs: at the first row from which the rest of the run is
  estimated to take no more than 10 s, and at the second-to-last row at the
  latest (`snapshots.final_meminfo_iteration` in the manifest). A 100-row
  cell with the default `N` of 50 thus has package `meminfo` at row 50 and at
  a row between 51 and 99, and the summary's Package PSS spans those two.
- `--stop-package <pkg>` / `--reboot-before`: optional pre-run cleanup.
- Stress modes (all default off; also accepted in matrix JSON with underscores,
  for example `"abort_phase": "cycle"`):
  - `--abort-phase {none,creating,initialized,preroll,seeking,cycle}`,
    `--abort-delay-ms <0..5000>`, `--abort-every <N>`: destroy the player
    mid-startup or mid-seek every `N`th iteration (status `aborted_*`).
  - `--present-timeout-ms <0..30000>`, `--abandon-retries <0..5>`: abandon
    players that do not present within the wall-clock deadline (status
    `abandoned` / `seek_abandoned`), always force a `0` ms gap before the next
    iteration, and optionally run up to `K` following iterations (counted out
    of `--iterations`) as a `0` ms-gap retry burst (`--abort-phase` suppressed
    during the burst; cleared on `ok`).
  - `--seek-zero-every <N>`: after initial presenting, seek back to `0` via
    `SbPlayerSeek` on every `N`th iteration (`iteration % N == 0`). On Android
    API < 34, `SbPlayerSeek` tears down and recreates `MediaCodec` unless
    `--experimental-features Media.EnableFlushDuringSeek=1` is passed.
  - `--memory-ballast-mb <0..2048>` (resident anonymous pages maintained per
    iteration to keep a `200` MiB `MemAvailable` floor) and `--cpu-load-threads
    <0..8>` / `--cpu-duty-pct <1..100>` (`nice(+5)` background workers).
  - `--switch-videos <clip1.dmp,clip2.dmp,...>` and `--switch-every-ms <N>`:
    during `--playback-ms > 0`, imitate in-player ABR resolution switches by
    cycling through the list every `N` ms of media time inside the same
    `SbPlayer`, starting each switched clip on a keyframe with monotonically
    continuing timestamps and logging each switch (`Endurance video switch #N:
    wall_ms=..., media_ms=..., stream_pts_ms=..., from=..., to=...`) for logcat
    correlation. All clips across `--video` and `--switch-videos` must use the
    same video codec (mixed codecs are rejected up front; e.g. AV1
    `vertical_{1080p,480p,720p}_24_fps_{399,397,398}_av1.dmp` or VP9
    `vertical_{1080p,480p,720p}_24_fps_{248,244,247}_vp9.dmp`). Respects
    `--max-video-resolution`: if a switched clip exceeds `max_video_size`,
    `MediaCodecVideoDecoder` raises `kSbPlayerErrorCapabilityChanged`, which is
    recorded as a real `playback_error` with its error message preserved (set
    `--max-video-resolution` at least as large as the largest switched clip, or
    omit it / start on the highest resolution).
  - `--concurrent-mode {none,holder,overlap}` (default `none`, test-only):
    forces two hardware video `MediaCodec` decoders to overlap inside the test
    process to probe vendor-level release-vs-create and preemption races
    (`OMX_ErrorInsufficientResources 0x80001000`,
    `OMX_ErrorResourcesPreempted 0x80001013`, `NO_MEMORY 0xfffffff4`). **Note:
    this is NOT a state the production web app creates on purpose** — it
    deliberately holds or overlaps a second `kSbPlayerOutputModeDecodeToTexture`
    `SbPlayer` alongside `kSbPlayerOutputModePunchOut` (bypassing Android's
    single-surface check in `player_create.cc`) while sharing one
    `FakeGraphicsContextProvider`.
    - `--concurrent-mode holder` with optional `--holder-video <clip.dmp>`
      (defaults to the first `--video` clip) and `--holder-recreate-every <N>`
      (`0` keeps one long-lived holder for the whole run; `N > 0` destroys and
      recreates it every `N` main iterations): keeps a video-only SDR
      `decode_to_texture` `SbPlayer` actively decoding in a loop on a background
      thread while the main player runs the normal endurance loop.
    - `--concurrent-mode overlap` with `--overlap-ms <-5000..30000>` (default
      `0`): creates player `N+1` before destroying player `N`, alternating
      `punch_out` and `decode_to_texture` on consecutive iterations so at most
      one `punch_out` player exists at any instant (`--color-mode hdr10` is
      rejected because Android `decode_to_texture` does not support HDR).
      - `overlap_ms > 0`: holds player `N` alive for `overlap_ms` ms after
        `N+1` presents (or aborts) before destroying `N` on the main thread.
      - `overlap_ms == 0`: destroys `N` on the main thread immediately after
        `N+1` presents (or aborts).
      - `overlap_ms < 0`: detaches `N` and runs `SbPlayerDestroy(N)` on a
        background thread concurrently with `SbPlayerCreate(N+1)` on the main
        thread (`-1` starts both simultaneously; `<-1` gives teardown
        `|overlap_ms|` ms head start so create lands mid-`release()`), joining
        the teardown thread before iteration `N+1` ends. `starboard/player.h`
        permits operating on distinct `SbPlayer` handles across threads (as in
        `multiple_player_test.cc`) and requires no calls on a handle once
        `SbPlayerDestroy` begins; note that `SbPlayerPrivateImpl::number_of_players_`
        (`player_internal.cc`) is a non-atomic log-only counter, so TSan would
        flag a benign data race on it under `overlap_ms < 0`.
    - Errors from **either** player are recorded as real failures (never
      counted as expected stress statuses): `error_message` attributes the
      source (`[main]`, `[holder]`, `[prev_overlap]`), and secondary-only
      errors set status `holder_error` or `overlap_error`. Every creation,
      recreation, and destruction of the secondary player logs an
      `Endurance concurrent ...` line for logcat correlation.
  - `--min-presented-ratio <0..1>` (`--endurance_min_presented_ratio`, matrix
    key `"min_presented_ratio"`, default `0` = off): detects silent hardware
    video decoder freezes and severe silent frame drops during
    `--playback-ms > 0` where no `SbPlayer` error is raised and
    `playback_dropped_video_frames` stays `0` (because
    `VideoFrameTracker::UpdateDroppedFrames()` only counts drops once a later
    frame renders and the media clock keeps advancing on audio). When `> 0` and
    `playback_video_frames_due > 0`:
    - `run_android_endurance.py` captures `dumpsys media.metrics` before,
      periodically during long runs (starting every 25 iterations and adapting
      down to 5 based on `Accepted` delta so Android's 2,000-entry ring buffer
      does not wrap), and after the run, joins each configured video
      `MediaCodec` record (filtered to the test app's UID / multi-user appId)
      to its iteration row, populates trailing columns `52..58`
      (`playback_video_frames_rendered` through `playback_video_output_source`),
      and evaluates `playback_video_output_frames / playback_video_frames_due`
      (and zero/first-frame-only output) against `--min-presented-ratio` before
      computing `manifest.json` counts and `host_exit_code`. This catches
      decoders that keep consuming input samples while rendering 0-40% of
      frames (for example MTK `c2.mtk.av1.decoder` on 2048-wide AV1), and
      recovers pure C++ input-heuristic false positives (returning
      `host_exit_code = 0` when all failed rows were recovered with no
      unrelated gtest failure).
    - When `dumpsys media.metrics` is unavailable (Linux, direct
      `run_player_benchmarks` runs, or devices without the `media.metrics`
      service), the stall check falls back to the in-process input-consumption
      measure `playback_video_frames_presented / playback_video_frames_due`.
    - When `0`, all trailing video progress and output columns are still
      populated without changing `status`.
  - `--start-trigger {none,surface,file:<absolute_path>}`
    (`--endurance_start_trigger`, matrix key `"start_trigger"`, default
    `none`), `--trigger-every <N>` (`--endurance_trigger_every`, matrix key
    `"trigger_every"`, default `0` = wait only before iteration `0`; `N >= 1`
    = wait before every iteration `i` with `i % N == 0`), and
    `--trigger-timeout-ms <1..3600000>` (`--endurance_trigger_timeout_ms`,
    matrix key `"trigger_timeout_ms"`, default `120000`): blocks before
    selected iterations until the activity returns to the foreground (to
    imitate switching back to YouTube while another app still holds a hardware
    decoder):
    - `surface` (Android only; requires `CobaltTestActivity`, which
      `player_benchmarks` bundles via `cobalt_testing_java`): polls
      `CobaltTestActivity`'s monotonic surface-return generation counter
      (incremented in `SurfaceHolder.Callback.surfaceCreated()` after
      `VideoSurfaceView` notifies native code, only after at least one
      `surfaceDestroyed()` has occurred on the active `SurfaceHolder`) together
      with `VideoSurfaceHolder::IsVideoSurfaceAvailable()`. The latch persists
      the last consumed generation across iterations (and syncs on unarmed
      iterations when `--trigger-every > 1` so stale returns from earlier
      unarmed iterations do not fire prematurely), so a foreground return that
      arrives while the immediately preceding iteration is still running or
      tearing down (before the next iteration arms) fires immediately with
      `latched=1` instead of timing out, while initial launch (`return_gen=0`)
      and currently backgrounded states never fire (5 ms poll while
      foregrounded, 1 ms poll once lost so wakeup is <= 1 ms on foreground
      return).
    - `file:<absolute_path>`: polls for `<absolute_path>` every 1 ms,
      records the trigger timestamp, and `unlink()`s the file. Remove any stale
      trigger file before starting the test.
    - While waiting in the background, the test holds **no** `SbPlayer` /
      hardware decoder, frees all `.dmp` sample buffers (retaining only a ~1 KB
      stream creation spec per clip), defers `FakeGraphicsContextProvider`
      (avoiding the 1920x1080 EGL PBuffer + GLES driver heap before the first
      trigger) and any `--memory-ballast-mb` / `--cpu-load-threads`, and calls
      `mallopt(M_PURGE, 0)` / `malloc_trim(0)`. When the trigger fires,
      `SbPlayerCreate()` is called immediately from the ~1 KB cached spec so
      `MediaCodec` creation begins right away while `.dmp` sample payloads
      reload in parallel on the test thread. Logs `Endurance trigger armed
      (iter=..., rss_kb=..., mem_available_kb=...)`, `Endurance trigger
      surface lost (...)`, and `Endurance trigger fired (...)` (or `Endurance
      trigger timeout (...)`, which fails the run with `status =
      trigger_timeout`).
    - `CobaltTestActivity` extends `Activity` directly (with
      `android:launchMode="singleTask"` in `AndroidManifest.xml.jinja2`) and
      guards process-wide initialization and `NativeUnitTest.postStart()` to
      run once per process so background --> foreground resume never spawns a
      duplicate test thread.
    - Example `adb` driving sequence (cross-app foreground return race):
      1. Start the endurance run in one terminal (or in the background):
         ```bash
         python3 starboard/benchmark/player/run_android_endurance.py \
           -d <SERIAL> \
           --runner out/android-arm_qa/bin/run_player_benchmarks \
           --bundle-dir /tmp/endurance_fg_return \
           --iterations 1 --playback-ms 5000 \
           --start-trigger surface --trigger-every 0 --trigger-timeout-ms 120000
         ```
      2. Wait until logcat prints `Endurance trigger armed`:
         ```bash
         adb -s <SERIAL> logcat -d -e "Endurance trigger armed"
         ```
      3. Switch to another video app so `CobaltTestActivity` loses its surface
         and the other app acquires a hardware decoder:
         ```bash
         adb -s <SERIAL> shell am start -n <OTHER_PKG>/<OTHER_ACTIVITY>
         ```
         (Confirm `Endurance trigger surface lost` in logcat, and wait until
         the other app is actively decoding video.)
      4. Bring the waiting test activity back to the foreground while the
         other app still holds its decoder:
         ```bash
         adb -s <SERIAL> shell am start -n \
           org.chromium.native_test/org.chromium.native_test.NativeUnitTestActivity
         ```
         (For `file:<path>`, remove any stale file beforehand with
         `adb -s <SERIAL> shell rm -f /sdcard/Download/endurance.trigger`, then
         trigger with `adb -s <SERIAL> shell "am start -n
         org.chromium.native_test/org.chromium.native_test.NativeUnitTestActivity
         && touch /sdcard/Download/endurance.trigger"`.)
  - Expected stress statuses (`aborted_*`, `abandoned`, `seek_abandoned`,
    `surface_lost`) do not count toward `failed_count` unless `SbPlayer`
    reports a non-surface-lost error callback; an iteration that fails with
    `Video surface is not available now` or `Video surface does not exist`
    while the activity is backgrounded is reported as `status = surface_lost`
    (with its original `error_code` / `error_message` preserved). Any other
    `SbPlayer` error during playback, a video stall under
    `--min-presented-ratio`, a `trigger_timeout`, or an error from a
    concurrent secondary player remains a real failure (`playback_error`,
    `playback_video_stalled`, `trigger_timeout`, `holder_error`,
    `overlap_error`).

To summarize that one bundle, pass its directory without a matrix:

```bash
python3 starboard/benchmark/player/summarize_endurance.py \
  --bundles-dir /tmp/endurance_single \
  --out-json /tmp/endurance_single/summary.json \
  --out-md /tmp/endurance_single/summary.md
```

Without `--matrix`, `--bundles-dir` may be a single bundle or a directory of
bundles (including `<name>/run_<N>` directories of repeated runs). Each bundle
found is reported as a cell, described by the arguments recorded in its
`manifest.json`; pairs and conditional cells need a matrix.

## Step 4: Reproduce the Full Baseline Endurance Matrix

Use `run_android_endurance_matrix.py` with
`starboard/benchmark/player/endurance_matrix_example.json` to run the full
multi-codec sweep unattended (single-clip `1000`-iteration churn across AV1,
VP9, and AVC at `1080p`/`720p`/`480p`, 3-clip cross-codec rotation, `5`-seek
churn, a `10,000`-iteration soak, and conditional `50`/`200`/`1000` ms gap
follow-up cells).

1. Preview per-cell commands without touching disk or `adb`:

   ```bash
   python3 starboard/benchmark/player/run_android_endurance_matrix.py \
     --matrix starboard/benchmark/player/endurance_matrix_example.json \
     -d <SERIAL> \
     --out-dir /tmp/endurance_matrix \
     --runner out/android-arm_qa/bin/run_player_benchmarks \
     --dry-run
   ```

2. Execute the matrix (or pass `--only '<glob>'`, such as `--only 'churn_*'`, to
   run a subset):

   ```bash
   python3 starboard/benchmark/player/run_android_endurance_matrix.py \
     --matrix starboard/benchmark/player/endurance_matrix_example.json \
     -d <SERIAL> \
     --out-dir /tmp/endurance_matrix \
     --runner out/android-arm_qa/bin/run_player_benchmarks
   ```

3. Generate JSON and Markdown summary reports:

   ```bash
   python3 starboard/benchmark/player/summarize_endurance.py \
     --matrix starboard/benchmark/player/endurance_matrix_example.json \
     --bundles-dir /tmp/endurance_matrix \
     --out-json /tmp/endurance_matrix/summary.json \
     --out-md /tmp/endurance_matrix/summary.md
   ```

### Resuming Interrupted Matrix Runs

Re-running the exact same `run_android_endurance_matrix.py` command on an
existing `--out-dir` resumes automatically:

- Any cell (or `run_1..run_N` sub-bundle when `repeat` is set) whose
  `manifest.json` and `results.csv` show a complete run (`setup_error` is
  `null`, `runner_timed_out` is `false`, and all requested rows are present or
  the test stopped early on a `*_hung` row) is skipped.
- A bundle whose manifest says the device was not awake during the run
  (`wakefulness.device_not_awake`) and that has failed iterations counts as
  incomplete (`device_not_awake_during_run`), since those failures come from
  the missing video surface. A bundle of an awake device in which every
  iteration is `create_failed` stays a completed cell with failures, as that
  can equally be what a configuration under test does; the runner logs a
  `NOTE` suggesting to check the device.
- Any incomplete bundle directory is moved aside to
  `<out-dir>/_incomplete/<name>.<timestamp>` and re-run; prior bundles are never
  deleted.
- Conditional cells (`run_if_any_failed`, `run_if_any_stalled`) run only when a
  referenced earlier cell recorded a failure or a stall (`>= --stall-ms`,
  default `1500` ms, on `create_to_presenting_ms`, `seek_max_ms`, or
  `destroy_ms`); otherwise they are recorded as `not_triggered`.
- Progress is recorded in `<out-dir>/matrix_state.json` and
  `<out-dir>/matrix.log`.

## Step 5: Reproduce Color-Metadata / Flushed-Seek A/B Comparisons

To evaluate a Starboard experimental feature flag (replace `<FEATURE_FLAG>=1`
below with the flag under test) across HDR10 startup, `BT.601` SDR startup, and
flushed-seek `BT.709 <-> BT.601` ABR transitions:

1. Create a paired matrix JSON file (for example, `/tmp/ab_matrix.json`) using
   `pair` and `arm` (`"off"` vs `"on"`):

   ```json
   [
     {
       "name": "pair1_vp9_hdr10_off",
       "pair": "pair1_vp9_hdr10",
       "arm": "off",
       "iterations": 200,
       "video": "vertical_1080p_24_fps_248_vp9.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "hdr10"
     },
     {
       "name": "pair1_vp9_hdr10_on",
       "pair": "pair1_vp9_hdr10",
       "arm": "on",
       "iterations": 200,
       "video": "vertical_1080p_24_fps_248_vp9.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "hdr10",
       "experimental_features": "<FEATURE_FLAG>=1"
     },
     {
       "name": "pair2_avc_bt601_off",
       "pair": "pair2_avc_bt601",
       "arm": "off",
       "iterations": 200,
       "video": "beneath_the_canopy_135_avc.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "bt601"
     },
     {
       "name": "pair2_avc_bt601_on",
       "pair": "pair2_avc_bt601",
       "arm": "on",
       "iterations": 200,
       "video": "beneath_the_canopy_135_avc.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "bt601",
       "experimental_features": "<FEATURE_FLAG>=1"
     },
     {
       "name": "pair3_av1_abr_seek5_off",
       "pair": "pair3_av1_abr_seek5",
       "arm": "off",
       "iterations": 150,
       "seeks": 5,
       "video": "vertical_1080p_24_fps_399_av1.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "abr_bt709_bt601",
       "experimental_features": "Media.EnableFlushDuringSeek=1"
     },
     {
       "name": "pair3_av1_abr_seek5_on",
       "pair": "pair3_av1_abr_seek5",
       "arm": "on",
       "iterations": 150,
       "seeks": 5,
       "video": "vertical_1080p_24_fps_399_av1.dmp",
       "audio": "beneath_the_canopy_aac_stereo.dmp",
       "color_mode": "abr_bt709_bt601",
       "experimental_features": "Media.EnableFlushDuringSeek=1,<FEATURE_FLAG>=1"
     }
   ]
   ```

   *(To compare more than two arms—for example `Default`, `ArmA`, `ArmB`, and
   `ArmAB`—omit `"pair"` and `"arm"` and list one cell per workload/flag
   combination.)*

2. Run the matrix and generate the `ON - OFF` comparison report:

   ```bash
   python3 starboard/benchmark/player/run_android_endurance_matrix.py \
     --matrix /tmp/ab_matrix.json \
     -d <SERIAL> \
     --out-dir /tmp/endurance_ab \
     --runner out/android-arm_qa/bin/run_player_benchmarks

   python3 starboard/benchmark/player/summarize_endurance.py \
     --matrix /tmp/ab_matrix.json \
     --bundles-dir /tmp/endurance_ab \
     --out-json /tmp/endurance_ab/summary.json \
     --out-md /tmp/endurance_ab/summary.md
   ```

## Step 6: Measure CPU, Memory, and Playback Against a Noise Floor

A cell with `"playback_ms"` plays each player, which adds the playback, CPU,
memory, and dropped-frame metrics to the latencies. Two runs of the same
configuration never give the same numbers, so run the baseline several times
with `"repeat"` to see how much they differ before reading an `ON - OFF` delta.
A `repeat` cell cannot itself be part of a pair; add it next to the pair with
the same workload as the pair's `"off"` cell:

```json
[
  {
    "name": "play_av1_baseline",
    "repeat": 5,
    "iterations": 20,
    "playback_ms": 30000,
    "video": "vertical_1080p_24_fps_399_av1.dmp",
    "audio": "beneath_the_canopy_aac_stereo.dmp"
  },
  {
    "name": "play_av1_off",
    "pair": "play_av1",
    "arm": "off",
    "iterations": 20,
    "playback_ms": 30000,
    "video": "vertical_1080p_24_fps_399_av1.dmp",
    "audio": "beneath_the_canopy_aac_stereo.dmp"
  },
  {
    "name": "play_av1_on",
    "pair": "play_av1",
    "arm": "on",
    "iterations": 20,
    "playback_ms": 30000,
    "video": "vertical_1080p_24_fps_399_av1.dmp",
    "audio": "beneath_the_canopy_aac_stereo.dmp",
    "experimental_features": "<FEATURE_FLAG>=1"
  }
]
```

Run and summarize it as in Step 5. In the report:

- **The Noise Floor section** lists for each `repeat` cell and each headline
  metric the minimum, median, and maximum across its complete runs
  (`play_av1_baseline/run_1` .. `run_5`), and `max - min` both as a value and
  as a percentage of the median (not for the RSS growth, which is itself a
  difference and can be near zero). Metrics that fewer than two runs report
  are left out.
- **The paired comparison section** gets, per pair, a table of every headline metric with `OFF`,
  `ON`, and `ON - OFF`. When a `repeat` cell has the same `iterations`,
  `video`, `audio`, `gap_ms`, `seeks`, `playback_ms`, `output_mode`,
  `color_mode`, and `experimental_features` as the pair's `"off"` cell, the
  table also shows that cell's `max - min` as the noise and whether
  `|ON - OFF|` exceeds it. A delta that does not exceed it cannot be told from
  run-to-run variation; one that does is worth repeating, as a spread measured
  over a few runs is itself only an estimate.

For a soak, use one long iteration, for example `"iterations": 1,
"playback_ms": 3600000`: the clip loops for the whole hour inside one player.
Playback metrics are reported for such a cell, but the latency and startup
metrics, which exclude row `0`, are not.

## Step 7: Screen Several Arms in One Pass

A full comparison needs several passes per arm, which takes hours. To decide
which of several ideas deserve that, `endurance_matrix_screening.json` runs
four short workloads, and `--arm` runs each of them once per arm:

| Cell | What it runs |
| :--- | :--- |
| `churn_aac` | 40 create/destroy iterations, AV1 1080p with AAC |
| `churn_opus` | 40 create/destroy iterations, AV1 1080p with Opus |
| `seek5` | 20 iterations with 5 seeks each |
| `play20s` | 6 iterations with 20 s of playback each (5 steady rows, the fewest that are compared) |

```bash
python3 starboard/benchmark/player/run_android_endurance_matrix.py \
  --matrix starboard/benchmark/player/endurance_matrix_screening.json \
  -d <serial> --runner out/android-arm_qa/bin/run_player_benchmarks \
  --out-dir <out-dir> \
  --arm base --arm skipflush=Media.SkipCodecFlushInDestructor=1 \
  --arm reuse=Media.ReuseVideoCodec=1

python3 starboard/benchmark/player/summarize_endurance.py \
  --matrix <out-dir>/matrix_expanded.json --bundles-dir <out-dir> \
  --out-json <out-dir>/summary.json --out-md <out-dir>/summary.md
```

Each `--arm NAME[=Key=<int>,...]` adds an arm; the first is the baseline, and
an arm without features (`--arm base2`) that follows it is a control. Every
cell of the matrix becomes the cells `<cell>.<NAME>`, with the arm's features
added to the cell's own, and the arms of consecutive workloads start one arm
later each so that no arm always runs first. The cells that were run are
written to `<out-dir>/matrix_expanded.json`, which is the matrix to give the
summarizer. The same grouping can be written by hand in any matrix with the
cell keys `screen_group`, `screen_arm` and `screen_baseline` (exactly one
`true` per group), for example to compare `"logcat_mode": "stream"` with
`"logcat_mode": "dump"` on one workload.

Time: about 5.5 minutes per arm on a Google TV Streamer and about 7 on a
slower TV, estimated from the wall times of longer cells of the same kinds
(not measured), so 22 to 30 minutes for four arms. About 40 to 65 s of every
cell is fixed (install, test listing, dumps); the 16 cells of four arms spend
half their time there.

The summary's screening section compares, per workload and metric, the median
of each arm over `ok` rows `1..N-1` with the baseline's:

- The baseline's own scatter is printed next to its median: the number of
  rows, the interquartile range, and the difference between the medians of
  the second and first half of its rows (a drift inside the cell).
- With fewer than 5 rows in either cell, no difference is called and no delta
  is printed (`not called`); the JSON keeps the delta with the verdict
  `too_few_rows`.
- If every row of each cell repeats one value (a quantized metric) and the
  two values differ, there is no scatter to measure against: `not called`
  (`no_spread` in the JSON).
- Otherwise the delta is printed with a threshold: twice the largest of the
  standard error of the difference of the two medians (from the two IQRs,
  `0.93 x IQR / sqrt(n)` per median, which assumes roughly normal rows), the
  baseline's half-split difference, and the control arm's delta if there is a
  control. Above the threshold the arm is a **candidate**, otherwise `within
  noise`.

One pass cannot show that a difference repeats, and the threshold knows
nothing of the drift between cells unless a control arm measures it. How often
the rule calls a candidate where there is none was measured on recorded
bundles of three devices, by comparing passes of the same arm with each other,
cut to the iteration counts above (1080 comparisons each way; the passes were
about an hour apart, further than the cells of one screening run):

| Device | Without a control arm | With a control arm |
| :--- | ---: | ---: |
| Google TV Streamer | 8% | 4% |
| Sony BRAVIA | 5% | 3% |
| Xiaomi Mi Stick 4K | 22% | 10% |

On the Mi Stick nearly all of it is startup and seek time with AAC, where the
median of the same arm moved by up to 50 ms between passes: 17 of 36 such
comparisons were candidates without a control and 8 of 36 with one. So give a
control arm (`--arm base --arm base2 ...`) whenever the time allows, expect
about one false candidate in twenty comparisons even then, and do not screen
AAC startup on that device in one pass. A candidate is a reason to run the
full passes; it is not a result, and `within noise` does not show the absence
of a difference. Failed and slow rows are listed per arm and not compared.

## What a Bundle Contains and How to Read the Output

Each cell bundle directory (`<out-dir>/<cell_name>/`) contains:

- `results.csv`: per-iteration `SbPlayer` API timings, `status`, `error_code`,
  and `error_message`, followed by the
  [CPU, memory, and playback columns](#cpu-memory-and-playback-columns), plus
  `#` header lines recording the runtime configuration (`video`, `audio`,
  `output_mode`, `color_mode`, `playback_ms`, `experimental_features`, etc.).
- `manifest.json`: run arguments, Android device/SoC properties, `boot_id`
  continuity check, wall duration, exit codes, CSV status counts, snapshot
  inventories, under `out_of_process_sampling` what the out-of-process
  sampler could and could not read, and under `wakefulness` the `mWakefulness`
  of the device before the run (`initial`), after the wakeups of the check
  before the run (`preflight_wakeups_sent`, `after_preflight`,
  `resumed_activity_after_preflight`, `resumed_activity_readable`), and right
  after the test exited (`at_end`), at those two moments also
  `lastUserActivityTime` and `lastUserActivityTimeNoChangeLights` of
  `dumpsys power` as uptime and age in ms (`user_activity_after_preflight`,
  `user_activity_at_end`; `null` where the output has no such line, whose
  format was not checked on a device), every keep-awake key event with its time, the wakefulness read
  just before it, and the return code of the key command
  (`keep_awake_pings`), the ones before which the device was not awake
  (`not_awake_during_run`), and `device_not_awake`: `true` if it was not
  `Awake` at the end or before any of those key events. Values are `null`
  when `dumpsys power` could not be read, in which case the run proceeds
  unchecked.
- `proc_samples.csv`, `sys_samples.csv`, and `proc_list.txt`: see
  [Out-of-Process Samples](#out-of-process-samples).
- `runner.log`: combined stdout and stderr of `run_player_benchmarks`.
- `logcat.txt`: continuous `adb logcat -v threadtime` across the run (useful for
  counting hardware `MediaCodec` creations, `MediaCodec::reclaim` calls, and
  vendor HAL transitions), or with `--logcat-mode dump` the device's log
  buffers read once after the test.
- `startup_phases.csv`: where the startup time of each player went; see
  [Startup Phases](#startup-phases).
- `audio_sink.json`: which audio sink the cell ran; see
  [Audio Sink Facts, Device State and Logcat Capture](#audio-sink-facts-device-state-and-logcat-capture),
  which also describes the `device_state` and `logcat` keys of the manifest.
- `exit_info.txt`: post-run `dumpsys activity exit-info org.chromium.native_test`
  diffed against pre-run state (`process_exit_info` in `manifest.json`), so a
  test process killed by Android LMK (`REASON_LOW_MEMORY`) is classified as
  `lmk_killed` rather than a codec error. `manifest.json` and
  `summarize_endurance.py` also report `field_error_count` /
  `field_signature_errors` for `MediaCodec` / OMX field error lines (`start
  failed`, `Failed to reinitialize codec`, `0x80001009`, `0x80001000`,
  `queue(Secure)InputBuffer` status `10`).
- `display.txt`, `meminfo_start.txt`, `meminfo_end.txt`, and `dumpsys/`
  (a `dumpsys` service the device does not have, such as `media.codec` where
  the codec service is not registered under that name, is not saved but
  listed once in the manifest under `snapshots.unavailable_dumpsys_services`):
  system display/memory dumps plus periodic (`iter_NNNNN_meminfo_pkg.txt`,
  `iter_NNNNN_codec.txt`, `iter_NNNNN_resource_manager.txt`) and anomaly
  (`anomaly_iter_NNNNN_<reason>_*.txt`) snapshots.

### CPU, Memory, and Playback Columns

`results.csv` keeps its original columns in their original order and appends
these. A column is empty when its value does not apply to the row or the
platform does not provide it.

| Column | Meaning |
| :--- | :--- |
| `startup_wall_ms` | Wall time from just before `SbPlayerCreate` until the test thread has seen `kSbPlayerStatePresenting` (slightly longer than `create_to_presenting_ms`, which ends inside the status callback). Empty if the player did not present. |
| `startup_cpu_ms` | CPU time (user and system, all threads) the test process consumed over `startup_wall_ms`, from `clock_gettime(CLOCK_PROCESS_CPUTIME_ID)`. |
| `playback_wall_ms` | Wall time spent in the playback phase, including its restarts. Empty, like the other `playback_*` columns, if the phase did not start. |
| `playback_cpu_ms` | CPU time the test process consumed over `playback_wall_ms`. |
| `playback_media_ms` | Media time played during the phase, summed over the passes through the clip: the change of `SbPlayerInfo::current_media_timestamp` from the start of the phase, or from the moment the player presents again after a restart, to the end of that pass. The player refreshes that value every 200 ms and extrapolates it in between, and just after it starts presenting the value can still be the stale one, so each pass can be over-counted by up to 200 ms. In local Linux runs a 2 s phase without restarts read 70 to 95 ms too much. |
| `playback_loops` | Number of restarts from `0` during the phase. |
| `playback_total_video_frames` | Number of video frames of the clip whose timestamps lie in the media time played during the phase, summed over the passes: the frames that were due. Computed by the test from the clip, with the same inexact ends as `playback_media_ms`. |
| `playback_dropped_video_frames` | Increase of `SbPlayerInfo::dropped_video_frames` during the phase. |
| `rss_kb` | `VmRSS` of the test process from `/proc/self/status`, read after `SbPlayerDestroy` returns. Empty where that file does not exist (it exists on Linux and Android). |
| `rss_peak_kb` | `VmHWM` from the same file: the highest `VmRSS` since the process started. |
| `playback_written_video_frames` | Increase of `SbPlayerInfo::total_video_frames` during the phase: the video samples written to the player. This column comes after `end_epoch_ms`. |
| `playback_steady_media_ms`, `playback_steady_wall_ms`, `playback_steady_spans` | Media time and wall time over the steady spans of the phase, and their number; see [The Playback Clock Rate](#the-playback-clock-rate). These columns come after `playback_written_video_frames`. `0.000`, `0.000` and `0` if no span was long enough. |
| `playback_early_dropped_video_frames` | Increase of `SbPlayerInfo::dropped_video_frames` over the first second of the playback phase. Empty if the phase ended sooner. |
| `playback_steady_rate`, `playback_steady_max_residual_ms` | The clock rate fitted over the steady spans and the largest distance of a read from the fitted line; see [The Playback Clock Rate](#the-playback-clock-rate). Empty if no span was long enough. |
| `seek_wall_ms`, `seek_cpu_ms` | Wall time and test-process CPU time spent across the seek phase (including `--seek-zero-every` seeks). Empty if no seeks ran. |
| `stress_action` | Stress action applied to the iteration (for example `abort_preroll`, `abandon_timeout`, `retry_burst`, `seek_zero`), or empty when none applied. |
| `mem_available_kb` | Device `MemAvailable` from `/proc/meminfo` in kB at iteration end (`stress_action`, `mem_available_kb`, `playback_video_switches`, `concurrent_mode`, `concurrent_alive`, `concurrent_overlap_ms`, `prev_overlap_destroy_ms`, `playback_video_frames_due`, `playback_video_frames_presented`, `playback_video_first_frame_only`, `playback_video_samples_written`, `playback_video_samples_consumed`, `playback_video_samples_consumed_preroll`, `trigger_wait_ms`, `trigger_to_create_ms`, `trigger_to_initialized_ms`, `trigger_to_presenting_ms`, `playback_video_frames_rendered`, `playback_video_frames_released`, `playback_video_frames_dropped_codec`, `playback_video_output_latency_n`, `playback_video_output_latency_unknown`, `playback_video_output_frames`, and `playback_video_output_source` are columns 35..58 at the end of the row). |
| `playback_video_switches` | Number of in-player ABR resolution switches executed during the playback phase (empty if the playback phase did not start; `0` when `--switch-videos` is off). |
| `concurrent_mode` | Concurrent two-decoder mode applied to the iteration (`holder`, `holder_recreated`, `holder_restarted`, or `overlap`), or empty when `--concurrent-mode` is `none`. |
| `concurrent_alive` | `1` if the second hardware decoder was alive simultaneously with the main player during the iteration, `0` otherwise, or empty when `--concurrent-mode` is `none`. |
| `concurrent_overlap_ms` | Measured wall milliseconds during which both `SbPlayer` handles were simultaneously alive on this iteration, or empty when `--concurrent-mode` is `none` or no overlap occurred. |
| `prev_overlap_destroy_ms` | In `overlap` mode, `SbPlayerDestroy` wall time (ms) of player `i - 1` destroyed during iteration `i`; keeps `destroy_ms` strictly for iteration `i`'s own player (empty when deferred to `i + 1`) so no destroy stall is misattributed or dropped on final/failed rows. Empty when not in `overlap` mode or no previous player was destroyed on this row. |
| `playback_video_frames_due` | Number of video frames of the clip due for the media time played during the playback phase (same count as `playback_total_video_frames`, paired directly with `playback_video_frames_presented`; empty if playback did not start or there is no video stream). |
| `playback_video_frames_presented` | Estimated video frames decoded/presented across played passes: `max(0, sum_pass(min(pass_due, pass_consumed_total)) - playback_dropped_video_frames)`, where `pass_consumed_total` counts video samples deallocated via `SbPlayerDeallocateSampleFunc` across preroll + active playback for each played pass's seek ticket (excluding pre-seek decode-only frames, seek flushes, and teardown). Empty if playback did not start or there is no video stream. |
| `playback_video_first_frame_only` | Initially computed in-process (`1` if `playback_video_frames_due > 0` and either `playback_video_frames_presented == 0` or zero additional video samples were consumed during active playback while unconsumed samples remained and due frames exceeded preroll plus a ~200 ms clock-jitter margin, `0` otherwise); during host `dumpsys media.metrics` enrichment it is updated from the authoritative `playback_video_output_frames` (`1` iff `output_frames == 0` or `output_frames <= 1 and due > 5`, `0` otherwise). Empty if playback did not start or there is no video stream. |
| `playback_video_samples_written` | Raw video samples written with timestamp >= seek target across all played passes (including each pass's preroll, excluding pre-seek decode-only frames from earlier keyframes). Empty if playback did not start or there is no video stream. |
| `playback_video_samples_consumed` | Raw total video samples deallocated via `SbPlayerDeallocateSampleFunc` across preroll and active playback of all played passes (excluding pre-seek decode-only frames, seek flushes, and teardown). |
| `playback_video_samples_consumed_preroll` | Subset of `playback_video_samples_consumed` deallocated during preroll before the active playback window opened (`consumed_play = consumed - consumed_preroll`). |
| `trigger_wait_ms` | Wall ms spent waiting between `Endurance trigger armed` and `Endurance trigger fired` (or timeout). Empty when `--start-trigger` did not arm on this row. |
| `trigger_to_create_ms` | Wall ms from `Endurance trigger fired` to `SbPlayerCreate()` start. Empty when no trigger fired or `SbPlayerCreate()` was not called. |
| `trigger_to_initialized_ms` | Wall ms from `Endurance trigger fired` to `kSbPlayerStateInitialized` (on Android, immediately after `MediaCodecVideoDecoder` and `MediaCodecAudioDecoder` finish creation in `FilterBasedPlayerWorkerHandler::Init()`). Empty when no trigger fired or the player did not initialize. |
| `trigger_to_presenting_ms` | Wall ms from `Endurance trigger fired` to `kSbPlayerStatePresenting`. Empty when no trigger fired or the player did not present. |
| `playback_video_frames_rendered` | Host-joined sum of `android.media.mediacodec.frames-rendered` across configured video decoder `MediaCodec` instances matched to this iteration from `dumpsys media.metrics` (populated on Android 12+ / API 31+ `punch_out`; empty when unavailable or on platforms/modes that do not emit `frames-rendered`, including Android 9-11 and `decode_to_texture`). Note: some devices (e.g. Google TV Streamer / kirkwood MT8696 Android 14) emit `frames-rendered=0` and `first-render-time-us=0` even during healthy playback; see `frames_rendered_supported` in `manifest.json` and `playback_video_output_source`. |
| `playback_video_frames_released` | Host-joined sum of `android.media.mediacodec.frames-released` across matched video decoders from `dumpsys media.metrics`. In AOSP `MediaCodec::onReleaseOutputBuffer`, this increments (`VideoRenderQualityTracker::onFrameReleased`) **only** for non-empty output buffers released with `render=true` to a display `Surface` (`render=false` discards go to `frames-skipped` instead). Empty on Android 9-11 or `decode_to_texture`. |
| `playback_video_frames_dropped_codec` | Host-joined sum of `android.media.mediacodec.frames-dropped` across matched video decoders from `dumpsys media.metrics`. Empty when unavailable. |
| `playback_video_output_latency_n` | Host-joined sum of `android.media.mediacodec.latency.n` (decoded output frames with matched input-->output latency) across matched video decoders from `dumpsys media.metrics`. |
| `playback_video_output_latency_unknown` | Host-joined sum of `android.media.mediacodec.latency.unknown` (decoded output frames whose timestamp was not in MediaCodec's latency ring, common across clip loops) across matched video decoders from `dumpsys media.metrics`. |
| `playback_video_output_frames` | Authoritative output-side video frame count used by `--min-presented-ratio` when `media.metrics` matched this playback row: `playback_video_frames_rendered` when supported (`media_metrics_rendered`), else `playback_video_frames_released` when reported (`media_metrics_released`), else `max(0, (latency.n + latency.unknown) - playback_dropped_video_frames)` (`media_metrics_latency`), else `0` if a matched video codec emitted neither (`media_metrics_zero_output`). Empty when no `media.metrics` record matched (falls back to `playback_video_frames_presented`). |
| `playback_video_output_source` | Which basis produced the stall verdict for this playback row: `media_metrics_rendered`, `media_metrics_released`, `media_metrics_latency`, `media_metrics_zero_output`, or `input_consumed_fallback`. Empty when playback did not run with video or host enrichment did not run. |
| `end_epoch_ms` | Wall clock when the iteration ended, after `SbPlayerDestroy` and the memory reading, in the same clock as `start_epoch_ms`. Empty in the interim rows the watchdog writes. |

CPU load is `startup_cpu_ms / startup_wall_ms` and
`playback_cpu_ms / playback_wall_ms`, in cores (`1.0` is one core fully busy).
It covers the test process only. On Android that includes the `SbPlayer`
threads and the Java threads of the test, but not the `MediaCodec` decoders,
which run in system service processes; those are covered by the
out-of-process samples.

What the frame columns mean:

- `playback_total_video_frames` is the denominator for dropped frames. It
  does not come from the player: the test counts the frames of the clip with
  a timestamp inside each stretch of media time that was played. It is
  therefore above zero whenever anything was played, and about
  `playback_media_ms` times the frame rate.
- `playback_dropped_video_frames` is the increase during the phase of
  `SbPlayerInfo::dropped_video_frames`, which the player counts from its
  creation and does not reset on seeks. On Android it is populated in
  punch-out mode: on API level 34 and above (and in tunnel mode) it counts
  frames that were handed to the decoder for display at or after the seek
  position but for which `MediaCodec` reported a later frame as rendered
  first; below API level 34 it counts the decoded frames the renderer
  discarded for being more than 32 ms late. The player refreshes the value
  every 200 ms and only while it is in `kSbPlayerStatePresenting`, so drops in
  the last moments of a clip may be missing. (From reading the
  implementation.)
- `playback_written_video_frames` is the increase during the phase of
  `SbPlayerInfo::total_video_frames`, which counts the video samples written
  with `SbPlayerWriteSamples`. In Starboard
  (`starboard/shared/starboard/player/player_internal.cc`),
  `SbPlayerPrivateImpl::WriteSamples()` increments `total_video_frames_ +=
  number_of_sample_infos` on every video write and `GetInfo()` returns that
  write counter verbatim -- it is strictly **input-based**, never counting
  decoded or rendered output frames. Meanwhile `SbPlayerInfo::dropped_video_frames`
  on Android API >= 34 (`starboard/android/shared/video_frame_tracker.cc`)
  only updates inside `VideoFrameTracker::UpdateDroppedFrames()` when a later
  frame triggers `OnFrameRendered()`, so a completely frozen hardware decoder
  leaves `dropped_video_frames == 0`. `MediaCodecVideoDecoder::decoded_output_frames_`
  (`starboard/android/shared/media_codec_video_decoder.cc`) counts decoded
  output buffers, but is private to the decoder, resets to `0` on every
  `Reset()` / flush, and is only logged once on teardown (`Video codec
  teardown: inputs_written=..., decoded_frames_since_flush=...`). Because
  Android decoders also take a whole clip ahead of media time during preroll,
  do not use `playback_written_video_frames` as a denominator or an output
  count.
- `playback_video_frames_due`, `playback_video_frames_presented`,
  `playback_video_first_frame_only`, raw input-side counters
  (`playback_video_samples_written`, `playback_video_samples_consumed`,
  `playback_video_samples_consumed_preroll`), and host-joined output-side
  columns (`playback_video_frames_rendered`, `playback_video_frames_released`,
  `playback_video_frames_dropped_codec`, `playback_video_output_latency_n`,
  `playback_video_output_latency_unknown`, `playback_video_output_frames`,
  `playback_video_output_source`) track video decode/render progress without
  requiring any production code changes:
  - **Primary signal (output-side, host-joined via `dumpsys media.metrics`):**
    Because neither `SbPlayerGetInfo` nor `SbPlayer` callbacks expose decoded or
    rendered video frame counts in-process, `run_android_endurance.py`
    (via `endurance_media_metrics.py`) captures `dumpsys media.metrics` before
    the run (`media_metrics_before.txt`), periodically during long runs
    (`dumpsys/iter_*_media_metrics.txt`, starting every 25 iterations and
    shrinking adaptively down to 5 from the `Accepted` counter delta to keep
    each window under ~1,000 of Android's 2,000 ring-buffer entries), and after
    the run (`media_metrics_after.txt`). New configured video decoder records
    (`mode=video`, `encoder!=1`, ignoring unconfigured pre-configure OMX stub
    records that lack `width`/`height`/`mime`/`encoder`/output/error keys, and
    filtered to `org.chromium.native_test`'s UID or multi-user `appId = uid %
    100000` from `dumpsys package`) are joined to authoritative CSV rows by
    `[ts - lifetimeMs, ts]` temporal overlap (Android 11+ `{codec, ...}` format,
    handling both numeric and package-name tuples) or temporal proximity to
    `[row_start, row_end]` / `end_epoch_ms` (Android 9-10 `[1:codec:...]`
    format), with chronological order fallback when timestamps are absent. In
    `concurrent_mode=holder`, codecs whose lifetime crosses an iteration
    boundary by more than 1,000 ms are excluded as background holders, and any
    iteration where multiple codecs still cannot be separated cleanly falls
    back instead of summing holder frames onto the main row.
  - **Meaning of each `playback_video_output_source` value (in priority order):**
    - `media_metrics_rendered`: Matched video codec(s) reported
      `android.media.mediacodec.frames-rendered` AND the run's `before`/`after`
      probe across all UIDs proved the device actually delivers
      `onFrameRendered` callbacks (`frames-rendered > 0` and
      `first-render-time-us > 0`, recorded as `frames_rendered_supported=true`
      in `manifest.json`), without triggering the per-record unreported guard.
      `playback_video_output_frames` is the sum of `frames-rendered` (actual
      frames displayed by SurfaceFlinger on Android 12+ `punch_out`).
    - `media_metrics_released`: Matched video codec(s) reported
      `android.media.mediacodec.frames-released` while `frames-rendered` is
      unsupported on this device (`frames_rendered_supported=false` in
      `manifest.json`, e.g. Google TV Streamer / kirkwood MT8696 Android 14
      where `frames-rendered=0` and `first-render-time-us=0` on all video
      decoders) or unreported on that codec (`frames-rendered=0`,
      `first-render-time-us=0`, `frames-dropped=0`, and `frames-released >= 10`
      and `>= 0.8 * due`). In AOSP `MediaCodec::onReleaseOutputBuffer`,
      `frames-released` increments (`VideoRenderQualityTracker::onFrameReleased`)
      **only** when a non-empty decoded frame is released with `render=true` to
      a display `Surface` (`render=false` discards increment `frames-skipped`
      instead). It is therefore strictly preferred over `latency.n +
      latency.unknown`, which counts every dequeued output buffer regardless of
      whether Starboard later dropped or flushed it (e.g. on TCL wide AV1
      degradation, `latency.n + latency.unknown` stayed 148-183 while
      `frames-released` tracked `frames-rendered` within 0-6 frames at 2-93 and
      caught all 54/54 degraded rows).
    - `media_metrics_latency`: Matched video codec(s) did not report
      `frames-rendered` or `frames-released` (Android 9-11 or
      `decode_to_texture`, where `mIsSurfaceToDisplay` is false) but reported
      `latency.n` and/or `latency.unknown`. `playback_video_output_frames` is
      `max(0, (latency.n + latency.unknown) - playback_dropped_video_frames)`,
      summing both matched and post-loop/unknown-PTS decoded output buffers so
      looped healthy clips do not under-count.
    - `media_metrics_zero_output`: A configured video codec matched the
      playback row and released without reporting usable render metrics,
      `frames-released`, `latency.n`, or `latency.unknown` (zero decoded output
      buffers). `playback_video_output_frames` is `0`, while
      `playback_video_frames_rendered` stays empty so API 9-11 /
      `decode_to_texture` bundles do not get synthetic `0`s.
    - `input_consumed_fallback`: No usable, unambiguous `media.metrics` record
      matched this playback row (service unavailable, ring-buffer eviction,
      unconfigured stub only, or inseparable `holder` + main codecs).
      `playback_video_output_frames` is empty and the row retains the
      in-process input-consumption verdict (`playback_video_frames_presented`).
    - *(empty)*: Playback did not run with video (`playback_video_frames_due`
      is empty or `0`), or host enrichment did not run.
  - **How to judge a silent freeze:** Read `playback_video_output_source`
    first, then compare `playback_video_output_frames` against
    `playback_video_frames_due`:
    - If `playback_video_output_source` is `media_metrics_rendered`,
      `media_metrics_released`, or `media_metrics_zero_output`, a low ratio
      (`output / due < 0.5`) or `output <= 1` with `due > 5` is direct proof
      that the decoder failed to render/release frames to the `Surface`, even
      when `playback_video_samples_consumed` is high (`240`) and
      `playback_dropped_video_frames` is `0`.
    - If `playback_video_output_source` is `media_metrics_latency`, low
      `output / due` proves the decoder stopped producing decoded output buffers
      (or the renderer dropped them); a healthy ratio rules out a decoder stall
      (though it still cannot see post-MediaCodec display-composer bugs).
    - If `playback_video_output_source` is `input_consumed_fallback`, check
      `manifest.json`'s `media_metrics.fallback_rows_possible_eviction` and
      `fallback_rows_ambiguous_holder` -- a `status=ok` row under
      `input_consumed_fallback` only proves inputs were consumed and does not
      rule out an input-consuming silent freeze (cross-check `logcat.txt`
      `Video codec teardown` / `Video preroll timeout` if suspicious).
  - **In-process fallback signal (input-side):** When `dumpsys media.metrics`
    is unavailable (Linux, direct `run_player_benchmarks` runs, or devices
    without the service), `SbPlayerBenchmarkHelper` hooks
    `SbPlayerDeallocateSampleFunc` and credits
    `min(pass_due, pass_consumed_preroll + pass_consumed_play)` per played pass
    minus `playback_dropped_video_frames` into `playback_video_frames_presented`
    (retaining the Sony VP9 fast-preroll fix). When `--min-presented-ratio > 0`
    and an output-side count is available, `run_android_endurance.py`
    re-evaluates `status` on `ok` and pure C++ input-heuristic
    `playback_video_stalled` rows (never wiping secondary `[holder]` /
    `[prev_overlap]` / load errors) before summarizing `results.csv` and
    computing `host_exit_code` (recovering `host_exit_code` to `0` if every
    failed row was a recovered input-heuristic stall and `runner.log` shows no
    unrelated gtest failure).
  - **Limits of the output-side measure:**
    1. *Host-only via `run_android_endurance.py`*: raw on-device `results.csv`
       from `run_player_benchmarks` leaves columns 52..58 empty until enriched
       on the host; `endurance_media_metrics.py <bundle_dir>` can also inspect
       or enrich bundles post-hoc.
    2. *Android version & mode granularity*: Android 12+ `punch_out` measures
       actual Surface-rendered frames (`frames-rendered`), whereas Android
       9-11 and `decode_to_texture` only expose MediaCodec decoded output
       buffers (`latency.n + latency.unknown`); a driver bug that dequeues
       output buffers without compositing them to the display panel (or renders
       black/corrupt pixels) is not visible to `media.metrics`.
    3. *Ring-buffer capacity*: Android's `media.metrics` service discards
       records beyond ~2,000 entries system-wide; adaptive periodic snapshots
       (starting every 25 iterations, shrinking down to 5) prevent eviction on
       typical 34-50 records/iteration workloads, and `manifest.json` reports
       `media_metrics.discarded_delta` and `fallback_rows_possible_eviction`
       whenever eviction may have pushed rows to `input_consumed_fallback`.
    4. *Coarse per-codec aggregation & concurrent players*: `media.metrics`
       reports one summary per `MediaCodec.release()`, not per-pass or
       per-frame timestamps, so multi-codec iterations sum across codecs; in
       `concurrent_mode=holder`, when main and holder codecs cannot be
       separated (e.g. single-iteration holder runs or `decode_to_texture`
       main / Android 9-11 without `frames-rendered`), those rows fall back to
       `input_consumed_fallback` (`fallback_rows_ambiguous_holder`) rather than
       summing holder frames onto main.
    5. *Preroll frames included*: `frames-rendered` and `latency.n` cover the
       full lifetime of the `MediaCodec` (preroll + playback), so healthy
       ratios can slightly exceed `1.0` (e.g. `72 / 71 = 1.014`).

The summarizer reports the dropped-frame rate as the sum of
`playback_dropped_video_frames` over the sum of `playback_total_video_frames`.
In bundles of a test from before `playback_written_video_frames` existed,
`playback_total_video_frames` held the written count; the summary marks their
rate as "of frames written".

### The Playback Clock Rate

`playback_media_ms / playback_wall_ms` is not the rate of the player's clock.
Its wall time contains the restart of the clip (0.07 to 0.33 s per restart on
the devices measured) and the waits at both ends of each pass, during which
the media time stands still, so it read 0.96 to 1.02 with a correct clock and
its level cannot be compared between devices.

`playback_steady_rate` is the rate. The test reads the media time and a
monotonic clock together about every 50 ms. In each pass through the clip a
steady span starts at the first read made at least 1 s after the media time
of the pass was first seen to move (an audio sink can start well after the
player presents), and ends at the last read made while the media time was
still at least 1 s before the end of the clip, or at the last read of the
phase. A span therefore contains no seek, no start of the audio sink and no
end of media. Spans shorter than 2 s are dropped, so a pass needs a little
over 3 s of playback to give one: a 3 s phase has none (`playback_steady_spans`
is 0 and the rate columns are empty), a 20 s phase on a 10 s clip has two.

| Column | Meaning |
| :--- | :--- |
| `playback_steady_rate` | Slope of the least-squares line of media time over wall time through all reads of a span, averaged over the spans of the row by their wall time. 1.000000 is a clock at the right rate. |
| `playback_steady_max_residual_ms` | Largest distance of a read from the line of its span. |
| `playback_steady_media_ms`, `playback_steady_wall_ms` | Media and wall time between the first and last read of the spans, summed. Their quotient is the same rate from the span ends only, and the wall time tells how much playback the rate rests on. |
| `playback_steady_spans` | Number of spans. |

A stall in mid-playback lowers the rate exactly as a slow clock does: 300 ms
of stall in an 8 s span reads 0.9625, like a clock 4% slow. Two things tell
them apart. A slow clock leaves the reads on the line, so
`playback_steady_max_residual_ms` stays at the size of the read error, while a
stall bends the line and moves reads off it by a good part of its length. And
a slow clock lowers every row, while stalls hit single rows: compare the
median with `min .. max` in the summary.

What error remains:

- Derived from the code: the media time is the player's value from its last
  update, which happens every 200 ms, extrapolated with the monotonic clock at
  rate 1. If the true rate is `r`, a read is off by up to `(1 - r) x 0.2 s`.
  With the fit this moves single reads off the line and changes the slope
  little; nothing for a correct clock.
- Each update takes the position from the audio sink, which moves in steps of
  an audio buffer and is smoothed by the platform. How large that is on the
  devices has not been measured.
- Measured, on the Linux host only (the one place the test could be run while
  this was written): the clock there is not straight. Three rows of a 6 s
  phase read 1.033 to 1.035 with reads up to 78 ms off the line; rows of 12 s
  and 20 s phases read 1.001 to 1.003 with reads up to 133 ms off the line.
  That is the Linux audio path and says nothing about a device, but it shows
  what the two columns look like when a clock runs unevenly, and that the
  rate of a short span can be several percent off.
- Not checked: whether the two Android sinks account an underrun the same
  way. If one reports silence it inserted as played and the other does not,
  their rates differ through an underrun without either clock being slow.
  Check that in the sink code before comparing rates across sinks.
- A player without audio takes its media time from the system clock, so the
  rate is 1 by construction and says nothing.

Before reading any arm's rate on a device, check that the AudioTrack baseline
on that device reads 1.000 with a small residual. If it does not, the measure
is not usable there at that phase length.

### Audio Sink Facts, Device State and Logcat Capture

After the test, the runner writes into `manifest.json`, without changing any
earlier key:

- `audio_sink` (also saved as `audio_sink.json`): what `logcat.txt` says about
  the audio sink of the cell, extracted by `endurance_audio_facts.py`, which
  must sit next to the two scripts. `sink` is `audiotrack`, `aaudio_pull`,
  `both` or `none_logged`; `audiotrack.player_sinks_created` and
  `aaudio.pull_sinks_created` count the sinks (`both` also when AAudio was
  asked for, `aaudio.pull_sinks_requested`, and players still made AudioTrack
  sinks, even if no AAudio stream was ever created: a fallback is never
  reported as `aaudio_pull`; AAudio asked for and no sink of either kind is
  `aaudio_requested_none_created`); `aaudio.burst_frames` and
  `aaudio.requested_buffer_sizes` count streams by value;
  `aaudio.streams_closed`, `streams_with_xruns` and `xruns_per_stream` come
  from the `AAudio stream closed in N ms, xrun_count=N` line of the sink;
  `aaudio.reopen_*` and `fallback` count reopen and fallback lines (the first
  five fallback lines are kept as text); `mmap` holds the audioserver lines
  that tell an MMAP stream from one opened through a legacy `AudioTrack`
  (`create_mmap_buffer`, `mmap_entering`, `open_mmap_stream_status` by status,
  `legacy_client_open`, `perf_mode_changed`, and `audiotrack.fast_track_denied`)
  and `mmap.path`, the conclusion drawn from them: `mmap` (a
  `createMmapBuffer` line for every stream and no legacy open), `mostly_mmap`
  (for at least 9 in 10 streams and no legacy open: the rest are lines logd
  dropped, or legacy streams on a build that does not print the legacy line,
  and the counts cannot tell which), `legacy`, `mixed`, `unknown` or
  `no_aaudio_stream`. Read the counts beside the verdict.
  Every number is a count of log lines: logd drops lines under load, an
  AudioTrack sink logs no underrun count at all (`audiotrack.xruns_logged` is
  always `false`), a build whose AAudio sink lacks the close line has
  `aaudio.xruns_logged: false`, which is not zero underruns, and the
  audioserver lines are debug lines that a device build may not print, in
  which case `mmap.path` is `unknown`. Failed `openMmapStream` attempts decide
  nothing by themselves: one device logs two failed attempts and then opens
  the stream as MMAP.
  `python3 endurance_audio_facts.py BUNDLE/logcat.txt` prints the same for any
  bundle, and the summarizer recomputes it from `logcat.txt`, so bundles
  written before this existed are covered too.
- `device_state`: the state before the run, from what the preflight read:
  `boot_id`, `wakefulness`, `resumed_activity`, and `hdmi_sink` from the first
  `DisplayDeviceInfo` line of `dumpsys display` (`display.txt`): `line` is its
  `deviceProductInfo` field as printed (`null` when the device has read no
  EDID, which is how an unplugged or switched-off sink looks on the devices
  seen so far), `name` the product name in it, `state` the display state, and
  `readable` whether the output had the field. `null` if the run did not get
  as far as the dump.
- `logcat`: how `logcat.txt` was captured and whether it covers the test;
  see below.

`--logcat-mode` selects how `logcat.txt` is captured:

- `stream` (the default, as before): `adb logcat -v threadtime` runs for the
  whole run.
- `dump`: no stream of this script is open during the run; after the test it
  reads the device's log buffers once with `adb logcat -d`. The buffers are
  cleared and set to `--logcat-buffer-size` (default `16M`) before the run in
  both modes; if the test logs more than the buffer holds, the start of the
  log is lost.

One cell that happened to run without the stream started about 16 ms faster
than its siblings, which is why the mode exists: run the same cell in both
modes (a screen group with a `logcat_mode` per cell does it, see
[Step 7](#step-7-screen-several-arms-in-one-pass)) before trusting small
startup differences. The default has not been changed because the cost has not
been measured. Chromium's test runner, which `run_player_benchmarks` wraps,
clears the log and keeps a logcat stream of its own open while the test runs;
`dump` does not remove that one.

`manifest.logcat` records `mode`, `buffer_size_requested`, the return code of
`logcat -G` (`resize_return_code`; user builds may refuse it),
`buffers_at_start` (and in `dump` mode `buffers_at_end`: size and fill of each
buffer from `logcat -g`), `dump_return_code`, and what a scan of `logcat.txt`
found: `iteration_lines`, `first_iteration_logged`, `last_iteration_logged`,
`end_marker_found` (the runner writes one `endurance_runner: cell-end ...`
line with `adb shell log` after the test), `start_line_found` (the line the
test logs before its first iteration), `buffer_full_at_end` (`dump` mode: the
`main` buffer was at least 90% full when it was read), and from these
`head_lost` (the start line or the line of iteration 0 is missing, or the
buffer was full: in `dump` mode the buffer wrapped; logd keeps a wrapped
buffer about full, and on Android 11 it drops the lines of the noisiest
process first, so the start line alone does not prove the log is whole), `tail_lost` (the last row's line or the end marker is missing: in
`stream` mode the stream died, as happens when adb drops) and `complete`.
Counts taken from a log that is not complete are too low. logd also drops
single lines, so check the file before discarding a cell over `head_lost`.

### Startup Phases

`create_to_presenting_ms` says how long a start took, not where the time
went. `endurance_startup_phases.py` (which, like `endurance_audio_facts.py`,
must sit next to the scripts) reads that from `logcat.txt`: for every player,
the time after its `SbPlayerCreate() called` line of

| Column of `startup_phases.csv` | Log line |
| :--- | :--- |
| `audio_codec_start_ms`, `audio_codec_end_ms`, `audio_codec` | Java `Creating "<name>" decoder.` followed by `CreateAudioMediaCodec:` (absent for Opus, which is decoded in software without `MediaCodec`) |
| `video_codec_start_ms`, `video_codec_end_ms`, `video_codec` | the same with `CreateVideoMediaCodec:` |
| `audio_first_input_ms`, `video_first_input_ms` | `MediaCodec first input queued: type=...` |
| `audio_first_output_ms`, `video_first_output_ms` | `MediaCodec first output available: type=...` |
| `audio_sink_created_ms`, `audio_sink` | `Creating audio sink starts at` on the player worker (AudioTrack) or `AaudioAudioSink (Pull Mode) created` |
| `audio_prerolled_ms`, `video_prerolled_ms` | the first `Audio prerolled.` / `Video prerolled.` |
| `preroll_outcome`, `preroll_decoded_frames`, `preroll_input_buffers_sent`, `preroll_elapsed_since_seek_ms` | the first `Video preroll complete:` or `Video preroll timeout:` line: whether the video preroll ended on the frame count or on the timer, and with how many decoded frames |
| `destroy_start_ms` | `Destroying SbPlayerPrivateImpl` |
| `teardown_decoded_frames`, `teardown_inputs_written` | the last `Video codec teardown:` line |
| `trigger_to_create_ms`, `trigger_to_video_codec_start_ms`, `trigger_to_video_codec_end_ms` | logcat ms from `Endurance trigger fired` to `SbPlayerCreate() called`, Java `Creating "<video>" decoder.`, and C++ `CreateVideoMediaCodec:` |

and `iteration`, from the `Endurance iteration N` line that follows the
player. The runner writes the table as `startup_phases.csv`, one row per
player, and its summary into `manifest.startup_phases`; the summarizer
recomputes both from `logcat.txt`, over the players of `ok` rows `1..N-1`, so
bundles from before this existed have them. The first-input, first-output,
teardown and `elapsed_since_seek` values need a test binary that logs those
lines; with an earlier binary their columns are empty.

The times are the timestamps of the log lines: 1 ms resolution, taken when
the line was written. A line that logd dropped leaves its column empty for
that player and does not shift another player's times; a player whose
iteration line was dropped is left out of the summary and counted
(`players_without_iteration`).

The summary's **Startup Phases** table gives the medians of the durations
between these points (`endurance_startup_phases.DERIVED`), the share of starts
whose video preroll ended on the timer with the frames decoded then, the
frames decoded at presenting, which stream prerolled last, and the codecs torn
down with at most one decoded frame. The same durations are compared between
the arms of a screen group.

### The Startup Screening Matrix

`endurance_matrix_startup_screening.json` is a screening matrix (see
[Step 7](#step-7-screen-several-arms-in-one-pass)) for changes to startup,
written out with `screen_group` and `screen_arm` because some of its arms are
harness options and not feature keys. It is given to the matrix runner without
`--arm`, and to the summarizer as it is:

| Group | Workload | Arms |
| :--- | :--- | :--- |
| `g1_churn_aac` | 40 create/destroy iterations, AV1 with AAC | `base`, six arms, and `base_again`, which runs last and is the control |
| `g2_churn_opus` | the same with Opus | `base` and three arms |
| `g3_churn_aac_slow_feed` | AAC with the feed model: first write after 150 ms, 12 samples per write, 10 ms between writes | `base` and five arms |
| `g4_start_aac` | 12 iterations that play 2 s after presenting | `base` and two arms |
| `g5_churn_opus_ndk` | Opus with the AAudio sink, with and without a 300 ms gap | AudioTrack with the gap as baseline, two arms |

The feature keys named in it are those of one round of experiments; a key the
binary does not know is ignored by Starboard, so check in each cell's log that
its arm took effect before reading its numbers. The `C` arms cap the size the
video codec is configured for with `"max_video_resolution": "1920x1920"`
(runner option `--max-video-resolution`), which the test passes on as
`width=1920; height=1920` through the player settings extension, the way the
media pipeline does; the test fails on a platform without that setting. 24
cells: about 25 to 35 minutes per device by the same estimate as above, not
measured.

The 2 s playback of `g4_start_aac` is there for what a faster start can cost
afterwards: the summary's **First Second of Playback** table counts the frames
dropped in the first second, and the startup phase table the codecs torn down
with at most one decoded frame. A 2 s phase is too short for a clock rate.

### The Feed Model

By default the test hands samples to the player as fast as it asks for them,
from memory. No network does that, and a change that prepares decoders while
the player waits for data looks no faster than one that does not. Three
options, all `0` by default, change how samples are fed:

| Runner option (matrix cell key) | Effect |
| :--- | :--- |
| `--feed-first-write-delay-ms N` (`feed_first_write_delay_ms`) | No sample is written until `N` ms after each seek, the one that starts a player included. At most 2000. |
| `--feed-samples-per-write K` (`feed_samples_per_write`) | At most `K` samples in one write of a stream. |
| `--feed-write-interval-ms M` (`feed_write_interval_ms`) | At least `M` ms between two writes of the same stream. At most 1000. |

`K` samples every `M` ms has to stay above the rate at which the clip plays
(24 to 30 video frames and 43 to 50 audio frames a second for the test clips),
or playback starves and the row ends as `playback_stalled`. The settings are
written to the CSV header (`# feed_...`) and to `manifest.args`, and belong to
what a cell runs: cells that differ in them are not treated as the same
workload. On the Linux host a delay of 300 ms raised `create_to_presenting_ms`
from about 70 to 525 ms, and a delay of 200 ms raised each seek by about
190 ms. The numbers are a model, not a measurement of any network.

### Out-of-Process Samples

While the test runs, `run_android_endurance.py` samples over `adb` every
`--proc-sample-interval-sec` seconds, with one `adb shell` command per sample,
and once more as soon as the last CSV row has arrived, so that there is a
sample at the end of the test:

- `proc_samples.csv`: one row per sample and sampled process, with
  `host_epoch_ms`, `device_epoch_s` (`date +%s.%N` on the device, to the
  millisecond, or whole seconds where that `date` has no `%N`),
  `device_uptime_s` (`/proc/uptime`), `pid`, `role`, `name`, `utime_ticks` and
  `stime_ticks` (fields 14 and 15 of `/proc/<pid>/stat`), `cpu_ms` (their sum
  converted with the device's `getconf CLK_TCK`, or `100` if that fails, which
  the manifest records as `clk_tck_assumed`), `rss_kb` (`VmRSS` of
  `/proc/<pid>/status`), and `start_uptime_s` (field 22, the uptime at which
  the process started).
- `sys_samples.csv`: one row per sample, with the same three time columns,
  `cpu_total_ticks` and `cpu_idle_ticks` (idle plus iowait) from the first line
  of `/proc/stat`, and `mem_total_kb`, `mem_free_kb`, `mem_available_kb`,
  `cached_kb`, and `swap_free_kb` from `/proc/meminfo`.
- `proc_list.txt`: the output of `ps -A -o PID,NAME,ARGS` when sampling
  started, followed by the `ps -A -o PID,NAME` output of each sample in which
  the set of sampled processes changed.

Every sample also lists the processes with `ps -A -o PID,NAME` (plain `ps` on
releases without those options). The sampled processes are those whose name
matches the `_PROC_ROLE_PATTERNS`
table in `run_android_endurance.py`. Role `codec` is the media codec services,
whose names differ per device (`media.codec`, `media.swcodec`, `mediacodec`,
`*media.c2@*`, `*omx@*`, `*codec2*`); role `media` is `mediaserver`,
`media.extractor`, `audioserver`, the audio HAL service
(`android.hardware.audio.*`), `surfaceflinger`, and the graphics composer
service; role `test` is the test process. A process that appears in one
sample, such as a codec service started on demand or restarted, is sampled
from the next sample on; `start_uptime_s` lets the summarizer still count its
CPU time from its start. A process that has exited is listed in the manifest
under `exited_processes`; the CPU time it consumed after its last sample is
lost. If a device's codec service matches none of the patterns, find it in
`proc_list.txt` and add a pattern.

Reading other processes' `/proc` files, or listing them, may be denied to the
`adb` shell, notably on user builds. Sampling never fails the run: an
unreadable value leaves its column empty, and `manifest.json` records under
`out_of_process_sampling` for each of `codec_process_cpu`, `system_cpu`, and
`system_memory` either `"available": true` with a `sample_count`, or
`"available": false` with a `reason` (for example
`"/proc/<pid>/stat unreadable: ... Permission denied"`, or that no process
name matched the codec patterns), plus the sampled processes and the last
error text seen per source.

### Reading the Summary

In `summary.md` and `summary.json`:

- **Status per iteration:** `ok` when the iteration reaches
  `kSbPlayerStatePresenting`, completes any requested seeks, and returns from
  `SbPlayerDestroy` without error; otherwise a step-specific failure or watchdog
  `*_hung` status (`create_failed`, `initialize_failed`, `presenting_failed`,
  `seek_failed`, `error`, `create_hung`, `presenting_hung`, `seek_hung`,
  `destroy_hung`, etc.). The last row written for an iteration is authoritative.
- **Timings at the `SbPlayer` API boundary (ms):** `gap_ms` (previous
  `SbPlayerDestroy` return to `SbPlayerCreate` start), `create_ms`
  (`SbPlayerCreate` synchronous call duration), `create_to_initialized_ms` and
  `create_to_presenting_ms` (`SbPlayerCreate` start to asynchronous
  `kSbPlayerStateInitialized` and `kSbPlayerStatePresenting` callbacks),
  `seek_median_ms` and `seek_max_ms` (`SbPlayerSeek` call to asynchronous
  `kSbPlayerStatePresenting` callback when `seeks > 0`), and `destroy_ms`
  (`SbPlayerDestroy` synchronous call duration). Iteration `0` includes one-time
  process warm-up and is reported separately (`cold_row0`); steady-state
  distributions (`median`, `p95`, `p99`, `max`) use `status == "ok"` rows
  `1..N-1`, and the number of rows is printed with them. With fewer than 5
  such rows the report lists the values instead, since percentiles of so few
  say little (`summary.json` has them as `values` next to the statistics).
  Statistics in `summary.json` are rounded to 3 decimals for times in ms and
  to 6 for loads and ratios; spreads and deltas are computed from those and
  only the report rounds further.
- **Findings thresholds:**
  - **Failure:** any non-`ok` iteration (`failed_count > 0`).
  - **Stall:** any `ok` iteration with `create_to_presenting_ms`,
    `seek_max_ms`, or `destroy_ms` `>= --stall-ms` (default `1500` ms). The
    `Stalls` column counts these over all `ok` rows, row `0` included. The
    Slow Rows table splits them: for each of slow create
    (`create_to_presenting_ms`), slow seek (`seek_max_ms`), and slow destroy
    (`destroy_ms`), the count among all `ok` rows, the count among the steady
    rows `1..N-1`, and the rows concerned (`slow_rows` in `summary.json`).
  - **Drift:** steady `create_to_presenting_ms` last-100 `ok` median minus
    first-100 `ok` median exceeding both `--drift-ms` (default `50` ms) and
    `--drift-pct` (default `25%`) (`N/A` when fewer than 200 steady `ok` rows).
  - **Memory growth (`pss_growth`):** periodic `:test_process` package PSS delta
    `> --pss-growth-mb` (default `20` MB).
  - **Device not awake (`device_not_awake`):** the bundle's manifest has
    `wakefulness.device_not_awake` set; its failures are suspect.
- **Resource metrics (test process):** per bundle, from the appended CSV
  columns: startup CPU load over `ok` rows `1..N-1` and playback CPU load over
  all `ok` rows (so that a single-iteration soak reports it), each as
  `median / p95 / max` of the per-row load; total playback wall time and
  restarts; the median of `playback_media_ms / playback_wall_ms` (below `1`
  when playback stalled or spent time in restarts); dropped over total frames;
  `rss_kb` of the first and last row with their difference; and the highest
  `rss_peak_kb`. Bundles collected before the columns existed still summarize
  and show `N/A`.
- **Playback clock rate:** for bundles whose CSV has the steady-span columns,
  the median, range and pooled value of
  `playback_steady_media_ms / playback_steady_wall_ms`, the number of spans
  and their wall time, and the rows in which no span was long enough; see
  [The Playback Clock Rate](#the-playback-clock-rate).
- **Audio sink:** per bundle, the facts described under
  [Audio Sink Facts, Device State and Logcat Capture](#audio-sink-facts-device-state-and-logcat-capture),
  recomputed from `logcat.txt`.
- **Logcat capture and device state:** per bundle that has them in its
  manifest, the capture mode, whether the log covers the test, and the boot
  id, wakefulness, resumed activity and HDMI sink read before the run.
- **Out-of-process samples:** per bundle, over the samples taken from 0.5 s
  before the start of the first CSV row to 1.5 s after the end of the last one
  (`end_epoch_ms`; estimated from the row's timings in bundles of a test
  without that column). Sample times are `device_uptime_s` moved onto the
  device wall clock by the difference between the two in the samples. At
  least two samples are needed. The table shows how many were used and the
  time they span next to the duration of the test (which the span can
  exceed by up to that 2 s of slack), then: CPU load of the
  `codec` processes in cores (their CPU time over that span), the load of
  each codec process over the time it was itself observed, their highest
  `rss_kb`, system CPU busy percentage over all cores (`1 - idle / total`),
  and `MemAvailable` first, last, and minimum. A process that started after
  the start of that window is counted from its start with all the CPU time it
  has consumed;
  one that started before it needs two samples. When something is missing
  the table carries the reason.
- **Log-derived counts:** per bundle, the number of `logcat.txt` lines matching
  each row of the `LOG_PATTERNS` table in `summarize_endurance.py`; add a row
  there to count something new.
  - `video_codec_create_cpp` (`CreateVideoMediaCodec:`) counts the video
    codecs created through the Java bridge, hardware or software.
    `hw_decoder_create_java` counts the `Creating "<name>" decoder.` lines
    with a name that does not start with `c2.android.`, `c2.google.`, or
    `omx.google.` in any letter case (the rule the player uses for software
    decoders on releases without `MediaCodecInfo.isSoftwareOnly()`), that is
    hardware decoders, video or audio; `decoder_create_java` counts every such line.
    When video is decoded in hardware and audio in software, the first two
    agree unless `logd` dropped one of the lines, which is why both are
    reported. Codecs created through the NDK (`Media.NdkVideo`) log neither
    line and are counted as `ndk_codec_create` (`NdkMediaCodec created:`).
  - `codec_reinit` (`Reinitializing codec`), `mediacodec_reclaim`
    (`MediaCodec::reclaim(`), `codec_error`, and `video_frame_dropped`
    (`Video frame dropped:`, logged per dropped frame on API level 34 and
    above) are counted in the test process.
  - `codec_release_timeout` counts, from any process, the framework's
    messages for a codec that did not shut down in time (`forcing the release
    of codec` from `ACodec`, `failed to enter Loaded state` from
    `OMXNodeInstance`), which go with teardown stalls of seconds. One event
    logs up to two such lines, so the "Codec Teardown and Reclaim Timing"
    table also gives episodes: groups of these lines at most 5 s apart.
  - The same table times each `MediaCodec::reclaim(` line of the test
    process to the next log line of the same thread, which is when the call
    had returned at the latest. Most reclaims return at once and mean
    nothing; the table gives how many took at least 50, 400, and 1500 ms, the
    median and maximum, and the rows in which one took at least 400 ms
    (`blocking_reclaims` in `summary.json`). A thread that logs rarely makes
    a reclaim look longer than it was, and one that never logs again is
    counted as unfinished.
  - **Tagged log lines:** lines of the test process that match a row of the
    `TAGGED_LINES` table in `summarize_endurance.py` are counted per tag:
    `ReuseVideoCodec: <tag>` with a breakdown by `reason=`,
    `Skipped MediaCodec flush in destructor: type=<tag>`, and
    `PushBlankBuffersOnStop: set|released` with the median, p95, and maximum
    of its `stop_ms` and `release_ms` (negative values, which mean "not
    measured", left out). Add a row there for a new kind of line; paired
    comparisons show these counts for `OFF` and `ON` side by side.
  - `resource_reclaim` matches reclaim messages of any process. Its pattern,
    and that of `codec_create_retry` (any test-process line containing both
    "retry" and "codec" or "decoder"), are guesses: no log line of this kind
    was available to write them against, so check them against a log that has
    the event before relying on a `0`.
  - Counts marked as test-process only use lines whose pid is the test
    process, taken from ActivityManager's
    `Start proc <pid>:org.chromium.native_test:test_process` lines, or failing
    that from the pids that logged from `player_endurance_test.cc`. The
    `pid filter` column says which was used; `none` means neither was found
    and lines of all processes were counted.
  - Dropped log lines show as `chatty` lines (with the number of lines they
    say were dropped or collapsed) and as `Iteration lines missing`: the number
    of CSV rows whose `Endurance iteration <i> (...)` log line is absent.
    Above `0`, treat every count as a lower bound.
- **Codec creations by phase:** for bundles with a playback phase, the
  creation lines (`video_codec_create_cpp`, `hw_decoder_create_java`,
  `ndk_codec_create`) split by whether their log time falls inside the
  playback phase of a CSV row, with the count outside it per row and the count
  inside it per restart of the clip. A log line, which has local time and no
  year, is placed using the local time and epoch that each CSV row records
  for its start.
- **Paired `ON - OFF` comparisons:** When pairs of cells share `"pair"` with
  `"arm": "off"` and `"arm": "on"`, a section reports `ON - OFF` steady deltas
  for `create_to_presenting_ms`, `seek_median_ms` (when `seeks > 0`), and
  `destroy_ms`, followed per pair by `OFF`, `ON`, and `ON - OFF` for every
  headline metric that either arm reports: the latency medians, failed
  iterations, startup and playback CPU load of the test process, codec service
  CPU load, system CPU busy percentage, test process RSS (last row, peak,
  growth), minimum `MemAvailable`, dropped-frame rate, media over wall time,
  and the log-derived counts. Percentages are of the magnitude of the `OFF`
  value and are left out for the RSS growth. No deltas are reported unless
  both cells are complete; a cell whose manifest has
  `wakefulness.device_not_awake` and that has failed iterations counts as
  incomplete here as in the matrix runner, and is left out of the noise floor
  too.
- **Rates of slow and failed rows:** these are counts of rare events, for
  which a difference of medians says nothing. For each pair with two complete
  cells, and for each of slow create, slow seek, slow destroy, any of the
  three (all among steady `ok` rows), and failed rows (among all rows), the
  report gives the count out of the total for `OFF` and `ON` with the Wilson
  95% interval of each rate, and the two-sided p of Fisher's exact test of
  `ON` against `OFF`. For a `repeat` cell it gives the counts pooled over
  its complete runs with their Wilson interval, and the count of each run.
  Rows of one run are not independent draws (a device can have a bad few
  minutes), so read the p as a guide.
- **Noise floor:** a section reports the spread of the same headline metrics
  across the runs of each `repeat` cell; see
  [Step 6](#step-6-measure-cpu-memory-and-playback-against-a-noise-floor).
  Where a run has fewer than 5 steady `ok` rows, the spread of the metrics
  that are medians or percentiles over rows is given without a percentage.
- **Screening:** for each screen group of the matrix, the arms against the
  baseline; see [Step 7](#step-7-screen-several-arms-in-one-pass).
- **Section numbers:** sections 1 and 2 are always present; the paired
  comparisons, the noise floor and the screening follow, numbered in that
  order, when the matrix has pairs, `repeat` cells or screen groups.

## Operational Notes

- **Script tests:** `run_android_endurance_test.py` and
  `summarize_endurance_test.py` next to the scripts need neither `adb` nor a
  device: `python3 starboard/benchmark/player/run_android_endurance_test.py`.
- **Copying the scripts:** `run_android_endurance.py` and
  `summarize_endurance.py` import `endurance_audio_facts.py` and
  `endurance_startup_phases.py` from their own directory; copy them with the
  scripts. Without them the scripts still run, and the audio sink facts and
  startup phases are missing.

- **Result path for direct gtest runs:** When invoking `run_player_benchmarks`
  directly on Android without `run_android_endurance.py`, pass an absolute
  writable path such as `--endurance_csv=/sdcard/Download/endurance.csv`
  (`run_android_endurance.py` handles Android 11+ scoped storage paths and CSV
  pulling automatically).
- **Test APK replacement:** Running `player_benchmarks` on Android installs its
  `org.chromium.native_test` APK, replacing any APK with that package name
  already installed on the device.
