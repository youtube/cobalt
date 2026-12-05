# Cobalt: instructions for AI agents

Cobalt is YouTube's browser for TVs and other living-room devices, built as a
fork of Chromium. This file is for AI agents that write or review code in this
repository, including pull request review bots. For language style, follow the
Chromium style guides under `/styleguide/`. Further review rules are in
[`.gemini/styleguide.md`](.gemini/styleguide.md).

## Repository layout

| Path | Owner | Notes |
| --- | --- | --- |
| `cobalt/` | Cobalt | Browser application, shell, Cobalt media, Android and tvOS app code, CI tooling, test filters. |
| `starboard/` | Cobalt | Porting layer (OS abstraction). Public headers at the top, `shared/` for common implementations, `nplb/` for the platform conformance tests, and per-platform directories. |
| `.github/` | Cobalt | GitHub Actions workflows, CI configs (`.github/config/*.json`), and scripts. |
| Everything else (`base/`, `content/`, `media/`, `net/`, `third_party/blink/`, ...) | Upstream Chromium | Cobalt changes here are patches on top of Chromium that must be carried through every Chromium rebase. |

## Build flags

- `BUILDFLAG(IS_COBALT)`: any Cobalt build, including Android TV and tvOS.
- `BUILDFLAG(IS_STARBOARD)`: platforms that use Starboard as their OS layer
  (Evergreen and hermetic Linux); use it when calling Starboard
  OS-replacement functions. It is **false on Android and tvOS**
  (`is_starboard` in `cobalt/build/configs/starboard.gni`), so code under it
  doesn't run there. Check that a change gated on `IS_STARBOARD` wasn't meant
  for every Cobalt build.
- `BUILDFLAG(USE_STARBOARD_MEDIA)`: the Starboard media pipeline, which Android
  and tvOS also use. Gate calls to Starboard media functions on this flag, not
  on `IS_STARBOARD` (`cobalt/build/configs/BUILD.gn`).
- `BUILDFLAG(COBALT_MEDIA_ENABLE_*)`: optional Cobalt media features.

## Changes to upstream Chromium files

These rules keep future Chromium rebases cheap:

- Keep the diff against Chromium as small as possible. Do not reformat, reorder
  or rename upstream code that the change doesn't need to touch.
- Guard Cobalt-only code with `#if BUILDFLAG(IS_COBALT)` (or a narrower
  flag). Group Cobalt-only includes and code into as few guarded blocks as
  possible instead of scattering them.
- Label every `#endif` of a Cobalt guard with its exact condition, e.g.
  `#endif  // BUILDFLAG(IS_COBALT)` or `#endif  // !BUILDFLAG(IS_STARBOARD)`.
- Prefer adding Cobalt code in Cobalt-owned files (`cobalt/`, `starboard/`) and
  calling it from a small hook in the upstream file.

## Starboard API

Read [`starboard/doc/versioning.md`](starboard/doc/versioning.md) before
changing a public Starboard header.

- The supported range is `SB_MINIMUM_API_VERSION` to `SB_MAXIMUM_API_VERSION`,
  defined in `starboard/configuration.h`. Versions below the maximum are frozen:
  their APIs must not change.
- Adding or removing an API, or changing an API's semantics, requires a new
  Starboard API version and an entry in `starboard/CHANGELOG.md`. Comment-only
  clarifications and utilities built on existing APIs don't.
- Code that uses an API not present in every supported version must be guarded
  with an `SB_API_VERSION` check. Existing functionality must keep working when
  the check is false.
- Inside `starboard/`, log and check with `SB_LOG`, `SB_DLOG`, `SB_CHECK` and
  `SB_DCHECK`, not Chromium's `LOG` and `CHECK`.
- New or changed Starboard contracts need NPLB tests in `starboard/nplb/`
  ([`starboard/doc/principles.md`](starboard/doc/principles.md): "Trust but
  Verify").

## Things reviewers check

- **Flag gating.** Check that every change in runtime behavior is behind a
  feature flag, so it can be ramped with Finch and turned off remotely without
  a new release. Flag it when a behavior change isn't gated, or when the old
  behavior isn't kept intact while the flag is off. Use a `base::Feature`
  (`BASE_FEATURE`, e.g. in `cobalt/browser/features.h`) for browser code and a
  `STARBOARD_FEATURE` in `starboard/extension/feature_config.h` for code in
  Starboard. Changes that can't alter runtime behavior (tests, docs, CI,
  pure refactors) don't need a flag; for refactors, check that they really
  don't change behavior. A pull request that removes a flag after launch
  should say so.

- **Tests.** New features and bug fixes should come with unit tests
  (`CONTRIBUTING.md`). When a non-trivial change has none, ask why rather than
  demanding one. A disabled or failing test goes in the JSON filter for each
  affected platform under `cobalt/testing/filters/<platform>/`, not only one.
- **Device constraints.** Cobalt runs on TVs with little memory and slow CPUs.
  Flag unbounded caches and buffers, memory growth, extra work at startup, and
  hard-coded budgets that don't hold on low-memory devices.
- **Platform coverage.** Cobalt ships on Linux, Android TV, AOSP, Evergreen
  and tvOS. When a change touches shared code and it isn't clear that it is
  correct, or gated, on all of them, ask. Android code that calls APIs newer
  than the app's `minSdkVersion` needs a `Build.VERSION.SDK_INT` check and
  `@RequiresApi`; don't ask for checks on APIs the minimum already provides.
- **Finch features.** Storage migration and other early-startup code run before
  experiments are fetched, so a Finch feature read there always has its default
  value on the first run.
- **Ownership.** Prefer `std::unique_ptr` over `scoped_refptr` unless shared
  ownership is required. Class comments: see `.gemini/styleguide.md`.
- **Includes.** Include what you use. Remove includes and `*_EXPORT` macros
  that aren't needed.
- **New files** start with the Apache 2.0 license header used in existing
  Cobalt files, starting
  `Copyright <current year> The Cobalt Authors. All Rights Reserved.`
- **GitHub Actions** (`.github/`): network steps such as checkout and fetch
  should retry; watch for shallow fetches that drop the parents later steps
  need. Changes under `.github/` are owned by `@youtube/cobalt-ci-owners`.

## Out of scope for review comments

- Formatting and lint: pre-commit already runs clang-format, cpplint,
  gn-format, yapf, pylint, google-java-format and the Chromium presubmit bridge
  (see `.pre-commit-config.yaml`). The exception is formatting-only churn in
  upstream Chromium files, which the formatter can introduce: flag it (see
  "Changes to upstream Chromium files").
- Upstream Chromium code that the pull request doesn't change, unless the
  change makes it wrong.
- Backports and cherry-picks: follow the rule in `.gemini/styleguide.md`.

## Commits and pull requests

From [`CONTRIBUTING.md`](CONTRIBUTING.md):

- Subject line: `<tag>: <Imperative summary>`, at most about 50 characters, no
  trailing period. Prefer a component tag (`android`, `tvos`, `build`,
  `cobalt`, `evergreen`, `linux`, `media`, `net`, `posix`, `starboard`) over a
  type tag (`ci`, `cleanup`, `docs`, `feat`, `fix`, `refactor`, `revert`,
  `test`).
- Body wrapped at 72 characters, explaining what changed and why.
- At least one bug trailer: `Bug: <id>`, `Issue: <id>`, or `Fixed: <id>`
  (which closes the bug on merge).
- Feature work lands on `main`. Release branches are named `<major>.<purpose>`
  (e.g. `27.lts`) and take cherry-picks only.
- Avoid one-line pull requests that fix a single typo or warning; every PR
  costs hours of CI.
