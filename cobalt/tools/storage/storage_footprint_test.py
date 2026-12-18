#!/usr/bin/env python3
# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""Unit tests for cobalt/tools/storage/storage_footprint.py."""

import json
import os
import stat
import sys
import tempfile
import types
import unittest
from unittest import mock

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "..", ".."))
if _REPO_ROOT not in sys.path:
  sys.path.insert(0, _REPO_ROOT)

# pylint: disable=wrong-import-position
from cobalt.tools.storage import storage_footprint as sf
from cobalt.tools.storage import storage_monitor
# pylint: enable=wrong-import-position

PKG = "com.example.app"
APP = f"/data/data/{PKG}"
UD = f"{APP}/app_content_shell/content_shell"
DE = f"/data/user_de/0/{PKG}"


def _file(path, size, allocated=None):
  return sf.StatEntry(
      path, False, True, size, allocated if allocated is not None else
      ((size + 4095) // 4096 + 1) * 4096, 0)


def _dir(path):
  return sf.StatEntry(path, True, False, 4096, 8192, 0)


def _base_entries():
  return [
      _dir(APP),
      _dir(f"{APP}/app_content_shell"),
      _dir(f"{APP}/app_content_shell/BrowserStabilityMetrics"),
      _file(f"{APP}/app_content_shell/BrowserStabilityMetrics/1.pma", 135168),
      _dir(UD),
      _file(f"{UD}/Cookies", 24576),
      _file(f"{UD}/DIPS", 4096),
      _dir(f"{UD}/Local Storage"),
      _dir(f"{UD}/Local Storage/leveldb"),
      _file(f"{UD}/Local Storage/leveldb/000003.log", 1000),
      _dir(f"{UD}/Session Storage"),
      _file(f"{UD}/Session Storage/LOG", 300),
      _dir(f"{APP}/cache"),
      _dir(f"{APP}/cache/Cache"),
      _dir(f"{APP}/cache/Cache/Cache_Data"),
      _file(f"{APP}/cache/Cache/Cache_Data/index", 3000),
      _file(f"{APP}/cache/Variations", 85),
      _dir(f"{APP}/no_backup"),
      _file(f"{APP}/no_backup/androidx.work.workdb", 106496),
      _dir(DE),
      _dir(f"{DE}/cache"),
  ]


class BucketTableTest(unittest.TestCase):
  """Tests parsing the shared table and classifying paths."""

  def test_parses_the_shared_table(self):
    table = sf.load_bucket_table()
    self.assertEqual(len(table.buckets), 23)
    self.assertEqual(table.buckets[0], "Cookies")
    self.assertIn(sf.USER_DE, table.all_buckets())
    for root in ("UserData", "DirCache", "AppData"):
      self.assertTrue(
          any(r.root == root and not r.path for r in table.rules), root)

  def test_parses_wrapped_macros_and_comments(self):
    table = sf.parse_bucket_table("""
// COBALT_STORAGE_BUCKET(NotABucket)
COBALT_STORAGE_BUCKET(A)  // Trailing comment.
COBALT_STORAGE_BUCKET(B)
COBALT_STORAGE_PATH(UserData,
                    "x/y",
                    A)
COBALT_STORAGE_PATH(UserData, "", B)
""")
    self.assertEqual(table.buckets, ("A", "B"))
    self.assertEqual(table.classify("UserData", "x/y/z"), "A")
    self.assertEqual(table.classify("UserData", "x"), "B")
    with self.assertRaises(ValueError):
      sf.parse_bucket_table("COBALT_STORAGE_BUCKET(A)\n"
                            'COBALT_STORAGE_PATH(UserData, "x", A)')
    with self.assertRaises(ValueError):
      sf.parse_bucket_table("COBALT_STORAGE_BUCKET(A)\n"
                            'COBALT_STORAGE_PATH(UserData, "", Missing)')

  def test_classifies_like_the_browser(self):
    # Paths seen on Android TV devices, plus edge cases.
    table = sf.load_bucket_table()
    cases = [
        ("UserData", "", "OtherUserData"),
        ("DirCache", "", "OtherCache"),
        ("AppData", "", "OtherAppData"),
        ("UserData", "Cookies-journal", "Cookies"),
        ("UserData", "Network/Cookies-journal", "Cookies"),
        ("UserData", "Network/TransportSecurity", "NetworkState"),
        ("UserData", "Local Storage/leveldb/000003.log", "LocalStorage"),
        ("UserData", "WebStorage/QuotaManager-journal", "QuotaManager"),
        ("UserData", "DIPS-wal", "DIPS"),
        ("UserData", "Cache/Cache_Data/index", "CleanupTargets"),
        ("UserData", "old_Code Cache_000/js/index", "CleanupTargets"),
        ("UserData", "SharedStorage-wal", "CleanupTargets"),
        ("UserData", "BrowserStabilityMetrics/1.pma", "StabilityPma"),
        ("UserData", "Cookiesx", "OtherUserData"),
        ("UserData", "Cookies-journalx", "OtherUserData"),
        ("UserData", "Cookies-wal/x", "OtherUserData"),
        ("UserData", ".org.chromium.Chromium.abc", "OtherUserData"),
        ("DirCache", "Cache/Cache_Data/index", "HttpCache"),
        ("DirCache", "Code Cache/js/index-dir/the-real-index", "CodeCacheJs"),
        ("DirCache", "Code Cache/wasm/abc_0", "CodeCacheWasm"),
        ("DirCache", "Code Cache", "OtherCache"),
        ("DirCache", "ShaderCache/data_0", "ShaderCache"),
        ("DirCache", "font_unique_name_table.pb", "FontCache"),
        ("DirCache", "font_cache/Roboto.123.456.ttf", "FontCache"),
        ("DirCache", "crashpad/pending/1.dmp", "Crashpad"),
        ("DirCache", "Experiment Config", "OtherCache"),
        ("AppData", "app_content_shell", "OtherAppData"),
        ("AppData", "app_content_shell/BrowserStabilityMetrics/1.pma",
         "StabilityPma"),
        ("AppData", "files/x", "AndroidFiles"),
        ("AppData", "no_backup/androidx.work.workdb-wal", "AndroidNoBackup"),
        ("AppData", "databases/a.db", "AndroidDbAndPrefs"),
        ("AppData", "shared_prefs/b.xml", "AndroidDbAndPrefs"),
        ("AppData", "code_cache/c", "OtherAppData"),
        (sf.USER_DE, "cache/x", sf.USER_DE),
    ]
    for root, path, bucket in cases:
      self.assertEqual(table.classify(root, path), bucket, f"{root}:{path}")


class CollectionTest(unittest.TestCase):
  """Tests parsing stat output and aggregating a footprint."""

  def test_parse_stat_entries(self):
    entries = sf.parse_stat_entries("\n".join([
        f"41c0 4096 16 512 1794555816 {APP}",
        f"81b0 24576 56 512 1794555816 {UD}/Cookies",
        f"41c0 4096 16 512 1794555816 {UD}/Local Storage",
        "garbage line",
        f"zz 1 1 512 1 {APP}/bad_mode",
    ]))
    self.assertEqual([e.path for e in entries],
                     [APP, f"{UD}/Cookies", f"{UD}/Local Storage"])
    self.assertTrue(entries[0].is_dir)
    self.assertTrue(entries[1].is_file)
    self.assertEqual(entries[1].allocated, 56 * 512)
    self.assertEqual(entries[1].size, 24576)
    self.assertIn("\\( -type f -o -type d \\)", sf.find_stat_command([APP, DE]))

  def test_aggregate_attributes_nested_roots(self):
    table = sf.load_bucket_table()
    entries = _base_entries()
    footprint = sf.aggregate_footprint(entries, sf.android_roots(PKG), table)

    def alloc(prefixes):
      return sum(
          e.allocated
          for e in entries
          if any(e.path == p or e.path.startswith(p + "/") for p in prefixes))

    roots = footprint["roots"]
    self.assertEqual(roots["AppData"]["allocated_bytes"], alloc([APP]))
    self.assertEqual(roots["UserData"]["allocated_bytes"], alloc([UD]))
    self.assertEqual(roots["DirCache"]["allocated_bytes"],
                     alloc([f"{APP}/cache"]))
    self.assertEqual(roots["UserDe"]["allocated_bytes"], alloc([DE]))
    self.assertEqual(roots["UserData"]["files"], 4)
    self.assertEqual(roots["UserData"]["logical_bytes"],
                     24576 + 4096 + 1000 + 300)
    buckets = footprint["buckets"]
    # Every entry is in exactly one bucket.
    self.assertEqual(
        sum(b["allocated_bytes"] for b in buckets.values()),
        roots["AppData"]["allocated_bytes"] +
        roots["UserDe"]["allocated_bytes"])
    self.assertEqual(buckets["Cookies"]["allocated_bytes"],
                     alloc([f"{UD}/Cookies"]))
    self.assertEqual(buckets["Cookies"]["root"], "UserData")
    self.assertEqual(buckets["HttpCache"]["root"], "DirCache")
    self.assertEqual(buckets["StabilityPma"]["root"], "AppData")
    self.assertEqual(buckets["CleanupTargets"]["allocated_bytes"],
                     alloc([f"{UD}/Session Storage"]))
    self.assertEqual(buckets["IndexedDB"]["allocated_bytes"], 0)
    self.assertIsNone(buckets["IndexedDB"]["root"])
    folders = footprint["folders"]
    self.assertEqual(folders[""][0], roots["AppData"]["allocated_bytes"])
    self.assertEqual(folders["app_content_shell/content_shell"][0],
                     roots["UserData"]["allocated_bytes"])
    self.assertEqual(folders["user_de"][0], roots["UserDe"]["allocated_bytes"])
    self.assertEqual(folders["cache/Cache"][2], 1)
    self.assertEqual(footprint["files"][0][0],
                     "app_content_shell/BrowserStabilityMetrics/1.pma")

  def test_keeps_sqlite_companions_and_their_database(self):
    table = sf.load_bucket_table()
    entries = _base_entries() + [
        _file(f"{APP}/cache/Cache/Cache_Data/{i:04x}_0", 500000)
        for i in range(sf.NOTABLE_FILE_COUNT)
    ] + [_file(f"{UD}/DIPS-wal", 100000)]
    files = {
        f[0] for f in sf.aggregate_footprint(entries, sf.android_roots(PKG),
                                             table)["files"]
    }
    self.assertIn("app_content_shell/content_shell/DIPS-wal", files)
    self.assertIn("app_content_shell/content_shell/DIPS", files)


class TimelineTest(unittest.TestCase):
  """Tests the JSONL timeline, analysis, findings and reports."""

  def setUp(self):
    self.temp_dir = tempfile.TemporaryDirectory()  # pylint: disable=consider-using-with
    self.path = os.path.join(self.temp_dir.name, "run.jsonl")

  def tearDown(self):
    self.temp_dir.cleanup()

  def _write_run(self, extra_args=""):
    table = sf.load_bucket_table()
    timeline = sf.FootprintTimeline(
        self.path,
        package=PKG,
        platform="android",
        cuj="cold_start",
        interval_sec=1.0,
        extra_args=extra_args,
        roots=sf.android_roots(PKG),
        table=table)
    timeline.event(0.0, "cuj_phase", "cold_start")
    legacy = [_dir(f"{UD}/Cache")
             ] + [_file(f"{UD}/Cache/f{i}", 1 << 20) for i in range(3)]
    for t in range(0, 61):
      entries = _base_entries()
      if t < 32:
        entries += legacy
      if t >= 3:
        entries.append(_file(f"{UD}/DIPS-wal", 100000 * (t - 2)))
        entries += [
            _file(f"{APP}/cache/Cache/Cache_Data/{i}_0", 200000)
            for i in range(t - 2)
        ]
      if 40 <= t < 43:
        entries.append(_file(f"{UD}/Local Storage/leveldb/000005.ldb", 2 << 20))
      if t == 1:
        timeline.event(1.0, "launch", "https://www.youtube.com/tv")
      pid = 100 if t >= 3 else None
      timeline.sample(
          float(t), entries, pid=pid, io=(t * 4096, t * 8192) if pid else None)
    timeline.close()
    return timeline

  def test_round_trip_and_events(self):
    unused = sf.FootprintTimeline(
        self.path,
        package=PKG,
        platform="android",
        cuj="cold_start",
        interval_sec=1.0,
        extra_args="",
        roots=sf.android_roots(PKG),
        table=sf.load_bucket_table())
    self.assertFalse(os.path.exists(self.path))
    unused.close()
    self.assertFalse(os.path.exists(self.path))

    timeline = self._write_run(extra_args="--enable-features=X")
    self.assertEqual(timeline.sample_count, 61)
    loaded = sf.load_timeline(self.path)
    self.assertEqual(loaded.header["package"], PKG)
    self.assertEqual(loaded.header["extra_args"], "--enable-features=X")
    self.assertEqual(len(loaded.samples), 61)
    events = [(e["event"], e["t"]) for e in loaded.events]
    self.assertIn(("launch", 1.0), events)
    self.assertIn(("process_start", 3.0), events)
    # A truncated last line (interrupted run) is ignored.
    with open(self.path, "a", encoding="utf-8") as f:
      f.write('{"type": "sample", "t"')
    self.assertEqual(len(sf.load_timeline(self.path).samples), 61)
    with open(self.path, encoding="utf-8") as f:
      header = json.loads(f.readline())
    self.assertEqual(header["type"], "header")
    self.assertEqual(header["roots"]["UserData"], UD)

  def test_analysis_moments_groups_and_findings(self):
    self._write_run()
    analysis = sf.analyze(sf.load_timeline(self.path))
    labels = [(m.label, analysis.times[m.index]) for m in analysis.moments]
    self.assertEqual(labels, [("Start", 0.0), ("+10 s after launch", 13.0),
                              ("+30 s after launch", 33.0), ("End", 60.0)])
    self.assertEqual([g.name for g, _ in analysis.groups],
                     ["UserData", "DirCache", "AppData", sf.USER_DE])
    user_data_rows = [r.name for r in analysis.groups[0][1]]
    self.assertEqual(user_data_rows[0], "DIPS")  # The largest peak first.
    self.assertIn("IndexedDB", analysis.empty_buckets)
    self.assertEqual(analysis.total.series[-1],
                     sf.total_bytes(analysis.timeline.samples[-1]))

    titles = [f.title for f in analysis.findings]
    severities = [f.severity for f in analysis.findings]
    self.assertEqual(severities,
                     sorted(severities, key=["high", "medium", "info"].index))
    self.assertTrue(
        any(t.startswith("UserData holds ") and "budget" in t for t in titles),
        titles)
    self.assertTrue(
        any(
            t.startswith("DIPS-wal is ") and "its database" in t
            for t in titles), titles)
    self.assertTrue(
        any(t.startswith("HttpCache grew by") for t in titles), titles)
    self.assertTrue(
        any(t.startswith("LocalStorage peaked") for t in titles), titles)
    drop = next(
        f for f in analysis.findings
        if f.title.startswith("CleanupTargets dropped"))
    self.assertIn("storage cleanup", drop.details[0])
    self.assertFalse(any(t.startswith("LocalStorage dropped") for t in titles))

  def test_drop_events(self):
    mb = 1 << 20
    # pylint: disable=protected-access
    # A fall over several polls is one drop.
    self.assertEqual(
        [(e[1], e[2]) for e in sf._drop_events([4 * mb, 3 * mb, 2 * mb, mb])],
        [(0, 3)])
    # Drop, regrow, drop: churn.
    churn = [4 * mb, 2 * mb, 2 * mb, 4 * mb, 4 * mb, 2 * mb]
    self.assertEqual([(e[1], e[2]) for e in sf._drop_events(churn)], [(0, 1),
                                                                      (3, 5)])
    # Relatively small (2% of 100 MB) or small (200 KB) changes are not drops.
    self.assertEqual(sf._drop_events([100 * mb, 99 * mb, 98 * mb]), [])
    self.assertEqual(sf._drop_events([200 << 10, 0]), [])

  def test_multi_cuj_moments_use_cujs(self):
    timeline = sf.FootprintTimeline(
        self.path,
        package=PKG,
        platform="android",
        cuj="all",
        interval_sec=1.0,
        extra_args="",
        roots=sf.android_roots(PKG),
        table=sf.load_bucket_table())
    for t, name, detail in ((0.0, "cuj", "pause_flush"),
                            (0.5, "cuj_phase", "pre_pause"), (5.0, "cuj_phase",
                                                              "pause_flush"),
                            (10.0, "cuj", "warm_relaunch"), (10.5, "cuj_phase",
                                                             "warm_relaunch_1"),
                            (15.0, "cuj_phase", "warm_relaunch_2")):
      timeline.event(t, name, detail)
    for t in range(21):
      timeline.sample(float(t), _base_entries())
    timeline.close()
    analysis = sf.analyze(sf.load_timeline(self.path))
    self.assertEqual(
        [(m.label, analysis.times[m.index]) for m in analysis.moments],
        [("Start", 0.0), ("end of pause_flush", 9.0), ("End", 20.0)])

  def test_reports(self):
    self._write_run()
    html_path = os.path.join(self.temp_dir.name, "run.html")
    md_path = os.path.join(self.temp_dir.name, "run.md")
    analysis = sf.write_reports(self.path, html_path, md_path)
    with open(md_path, encoding="utf-8") as f:
      markdown = f.read()
    for text in ("## Storage Footprint by Bucket", "### Findings",
                 "### Footprint at key moments", "+10 s after launch",
                 "### Largest folders at the end", "### Largest files",
                 "| `DIPS` |", "**Total**"):
      self.assertIn(text, markdown)
    with open(html_path, encoding="utf-8") as f:
      page = f.read()
    for text in ("<svg", "id='findings'", "id='tree'", "UserData root",
                 "DIPS-wal"):
      self.assertIn(text, page)
    # The legacy cache deleted at t=32 s, and the LevelDB compaction peak.
    self.assertIn("<s>Cache</s><span class='tag'>deleted at t=32s (was 3.0",
                  page)
    self.assertIn("<span class='peak'>peak 2.", page)
    self.assertNotIn("<script", page)
    self.assertNotIn("src=", page)

    comparison = sf.format_comparison(analysis, analysis)
    self.assertIn("# Storage footprint comparison", comparison)
    self.assertIn("| `DIPS` |", comparison)
    self.assertIn("### Findings in B", comparison)

  def test_format_size(self):
    self.assertEqual(sf.fmt_size(0), "0")
    self.assertEqual(sf.fmt_size(512), "512 B")
    self.assertEqual(sf.fmt_size(4096), "4 KB")
    self.assertEqual(sf.fmt_size(3 << 20), "3.00 MB")
    self.assertEqual(sf.fmt_size(25 << 20), "25.0 MB")
    self.assertEqual(sf.fmt_delta(-4096), "-4 KB")
    self.assertEqual(sf.fmt_delta(4096), "+4 KB")


class StorageMonitorIntegrationTest(unittest.TestCase):
  """Tests that storage_monitor feeds both its tracker and the timeline."""

  def test_poll_feeds_tracker_and_timeline(self):
    with tempfile.TemporaryDirectory() as temp_dir:
      path = os.path.join(temp_dir, "run.jsonl")
      timeline = sf.FootprintTimeline(
          path,
          package=PKG,
          platform="android",
          cuj="manual",
          interval_sec=1.0,
          extra_args="",
          roots=sf.android_roots(PKG),
          table=sf.load_bucket_table())
      tracker = storage_monitor.StorageTracker(package=PKG)
      proc_io = storage_monitor.ProcIoSample(
          pid=7, read_bytes=4096, write_bytes=8192)
      # pylint: disable=protected-access
      storage_monitor._poll_for_duration(
          tracker,
          duration_sec=0.0,
          interval_sec=1.0,
          run_start_time=0.0,
          snapshot_fn=lambda: self.fail("uses entries instead"),
          proc_io_fn=lambda: proc_io,
          phase_label="manual",
          timeline=timeline,
          entries_fn=_base_entries)
      timeline.close()
      self.assertIn("app_content_shell/content_shell/Cookies",
                    tracker.file_records)
      self.assertEqual(tracker.pids_seen, {7})
      loaded = sf.load_timeline(path)
      self.assertEqual(len(loaded.samples), 1)
      self.assertEqual(loaded.samples[0]["pid"], 7)
      self.assertEqual(loaded.samples[0]["io"]["write_bytes"], 8192)
      self.assertEqual([e["event"] for e in loaded.events],
                       ["cuj_phase", "process_start"])

  def test_snapshot_from_entries_keeps_files(self):
    snapshot = storage_monitor.snapshot_from_entries(_base_entries(), PKG)
    self.assertEqual(snapshot["app_content_shell/content_shell/Cookies"],
                     (24576, 0))
    self.assertNotIn("app_content_shell/content_shell", snapshot)

  def test_parse_args_timeline_and_compare(self):
    args = storage_monitor.parse_args(
        ["--timeline", "/tmp/a.jsonl", "--compare", "a.jsonl", "b.jsonl"])
    self.assertEqual(args.timeline, "/tmp/a.jsonl")
    self.assertEqual(args.compare, ["a.jsonl", "b.jsonl"])


class EvergreenFootprintTest(unittest.TestCase):
  """Tests Evergreen roots, bucket table, local scanning, and report helpers."""

  def test_evergreen_bucket_table_classifies_starboard_paths(self):
    app_key = "aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY="
    table = sf.evergreen_bucket_table(app_key)
    cases = [
        ("UserData", "Network/Cookies-wal", "Cookies"),
        ("UserData", "Local Storage/leveldb/000003.log", "LocalStorage"),
        ("UserData", "BrowserStabilityMetrics/1.pma", "StabilityPma"),
        ("UserData", "Shared Dictionary/db", "CleanupTargets"),
        ("DirCache", "Cache/Cache_Data/index", "HttpCache"),
        ("DirCache", "Code Cache/js/abc_0", "CodeCacheJs"),
        ("DirCache", "Code Cache/wasm/xyz_0", "CodeCacheWasm"),
        ("DirCache", "Service Worker/CacheStorage/idx", "CacheStorage"),
        ("DirCache", "WebStorage/QuotaManager", "DirCacheQuota"),
        ("DirCache", "GrShaderCache/data_0", "GrShaderCache"),
        ("DirCache", "Experiment Config", "ConfigAndMetrics"),
        ("DirCache", "Metrics Config", "ConfigAndMetrics"),
        ("DirCache", "Variations", "ConfigAndMetrics"),
        ("DirCache", "migration_completed.txt", "ConfigAndMetrics"),
        ("AppData", ".cache/cobalt/crashpad_database/settings.dat", "Crashpad"),
        ("AppData", ".cache/cobalt/native_stability/acked.json",
         "NativeStability"),
        ("AppData", ".cache/cobalt/wvcdm.dat", "Widevine"),
        ("AppData", ".cache/cobalt/upnp_udn", "DialUdn"),
        ("AppData", ".cobalt_storage/cobalt_updater/prefs.json",
         "EvergreenUpdater"),
        ("AppData", ".cobalt_storage/installation_1/manifest.json",
         "EvergreenSlots"),
        ("AppData", ".cobalt_storage/installation_2/manifest.json",
         "EvergreenSlots"),
        ("AppData", ".cobalt_storage/installation_3/manifest.json",
         "EvergreenSlots"),
        ("AppData", ".cobalt_storage/installation_store_abc.pb",
         "EvergreenStore"),
        ("AppData", f".starboard.{app_key}.storage", "LegacyStorageRecord"),
        ("AppData", ".cache/cobalt/unknown.bin", "OtherCacheRoot"),
    ]
    for root, path, expected in cases:
      self.assertEqual(table.classify(root, path), expected, f"{root}:{path}")

  def test_scan_local_entries_and_evergreen_report_round_trip(self):
    app_key = "aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY="
    with tempfile.TemporaryDirectory() as temp_dir:
      home = os.path.join(temp_dir, "home")
      ud = os.path.join(home, ".cobalt_files", app_key)
      dc = os.path.join(home, ".cache", "cobalt", app_key)
      os.makedirs(os.path.join(ud, "Network"), exist_ok=True)
      os.makedirs(os.path.join(ud, "Session Storage"), exist_ok=True)
      os.makedirs(
          os.path.join(dc, "Service Worker", "CacheStorage"), exist_ok=True)
      os.makedirs(
          os.path.join(home, ".cache", "cobalt", "crashpad_database"),
          exist_ok=True)
      with open(os.path.join(ud, "Network", "Cookies"), "wb") as f:
        f.write(b"a" * 8192)
      with open(os.path.join(ud, "Session Storage", "000003.log"), "wb") as f:
        f.write(b"b" * 4096)
      with open(
          os.path.join(dc, "Service Worker", "CacheStorage", "index"),
          "wb") as f:
        f.write(b"c" * 16384)
      with open(
          os.path.join(home, ".cache", "cobalt", "crashpad_database",
                       "settings.dat"), "wb") as f:
        f.write(b"d" * 2048)
      os.symlink(
          os.path.join(ud, "Network", "Cookies"),
          os.path.join(home, "symlink_ignored"))

      entries = sf.scan_local_entries([home])
      self.assertFalse(any(e.path.endswith("symlink_ignored") for e in entries))

      jsonl = os.path.join(temp_dir, "eg.jsonl")
      html_path = os.path.join(temp_dir, "eg.html")
      md_path = os.path.join(temp_dir, "eg.md")
      roots = sf.evergreen_roots(home, app_key)
      table = sf.evergreen_bucket_table(app_key)
      tl = sf.FootprintTimeline(
          jsonl,
          package="evergreen-x64_qa",
          platform="evergreen-x64",
          cuj="mixed",
          interval_sec=2.0,
          extra_args="--evergreen_lite",
          roots=roots,
          table=table)
      tl.event(0.0, "cuj_phase", "session_001")
      tl.sample(0.0, entries, pid=101, io=(1024, 2048))
      tl.event(10.0, "cuj_phase", "session_002")
      tl.sample(10.0, entries, pid=101, io=(2048, 4096))
      tl.close()

      analysis = sf.write_reports(jsonl, html_path, md_path)
      with open(md_path, encoding="utf-8") as f:
        md = f.read()
      with open(html_path, encoding="utf-8") as f:
        html_out = f.read()
      self.assertIn("`CacheStorage`", md)
      self.assertIn("`Crashpad`", md)
      self.assertIn("`CleanupTargets`", md)
      self.assertIn("other files inside isolated HOME", md)
      self.assertNotIn("Java app", html_out)
      # Confirm CleanupTargets finding resolves UserData dynamically.
      cleanup_findings = [
          f for f in analysis.findings if "CleanupTargets" in f.title
      ]
      self.assertEqual(len(cleanup_findings), 1)
      self.assertIn("Session Storage", " ".join(cleanup_findings[0].details))

  def test_key_moments_caps_many_phases(self):
    app_key = "aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY="
    with tempfile.TemporaryDirectory() as temp_dir:
      home = os.path.join(temp_dir, "home")
      os.makedirs(os.path.join(home, ".cobalt_files", app_key), exist_ok=True)
      entries = sf.scan_local_entries([home])
      jsonl = os.path.join(temp_dir, "many.jsonl")
      tl = sf.FootprintTimeline(
          jsonl,
          package="evergreen-x64_qa",
          platform="evergreen-x64",
          cuj="mixed",
          interval_sec=1.0,
          extra_args="",
          roots=sf.evergreen_roots(home, app_key),
          table=sf.evergreen_bucket_table(app_key))
      for i in range(30):
        tl.event(float(i * 10), "cuj_phase", f"s{i + 1}")
        tl.sample(float(i * 10 + 1), entries, pid=10 + i)
      tl.close()
      analysis = sf.analyze(sf.load_timeline(jsonl))
      # Start + up to 12 phase checkpoints + End (+ optional +10s/+30s).
      self.assertLessEqual(len(analysis.moments), 16)
      self.assertEqual(analysis.moments[0].label, "Start")
      self.assertEqual(analysis.moments[-1].label, "End")

  def test_scan_local_entries_avoids_redundant_nested_traversal(self):
    with tempfile.TemporaryDirectory() as temp_dir:
      root = os.path.join(temp_dir, "root")
      sub = os.path.join(root, "nested")
      os.makedirs(sub, exist_ok=True)
      with open(os.path.join(sub, "file.bin"), "wb") as f:
        f.write(b"x" * 1024)

      real_scandir = os.scandir

      def _make_counter(recorded):

        def _counting_scandir(path):
          recorded.append(os.path.normpath(path))
          return real_scandir(path)

        return _counting_scandir

      for dirs in ([root, sub, root], [sub, root]):
        scanned = []
        with mock.patch.object(
            os, "scandir", side_effect=_make_counter(scanned)):
          entries = sf.scan_local_entries(dirs)
        self.assertEqual(len(scanned), len(set(scanned)))
        self.assertEqual(sorted(scanned), sorted([root, sub]))
        self.assertEqual(len(entries), 3)

  def test_scan_local_entries_falls_back_without_st_blocks(self):
    with tempfile.TemporaryDirectory() as temp_dir:
      root = os.path.join(temp_dir, "root")
      os.makedirs(root, exist_ok=True)
      file_path = os.path.join(root, "data.bin")
      with open(file_path, "wb") as f:
        f.write(b"x" * 1000)

      dir_stat = types.SimpleNamespace(
          st_mode=stat.S_IFDIR | 0o755, st_size=0, st_mtime=100)
      file_stat = types.SimpleNamespace(
          st_mode=stat.S_IFREG | 0o644, st_size=1000, st_mtime=200)

      class _FakeEntry:
        path = file_path

        def is_symlink(self):
          return False

        def stat(self, follow_symlinks=False):
          del follow_symlinks
          return file_stat

      class _FakeScandir:

        def __enter__(self):
          return iter([_FakeEntry()])

        def __exit__(self, *args):
          return False

      with mock.patch.object(os, "lstat", return_value=dir_stat):
        with mock.patch.object(os, "scandir", return_value=_FakeScandir()):
          entries = sf.scan_local_entries([root])

      by_path = {e.path: e for e in entries}
      self.assertEqual(by_path[root].allocated, 0)
      self.assertEqual(by_path[file_path].allocated, 1024)

  def test_evergreen_roots_rejects_user_data_equal_to_home(self):
    with self.assertRaises(ValueError):
      sf.evergreen_roots("/tmp/home", "app", user_data_dir="/tmp/home")
    with self.assertRaises(ValueError):
      sf.evergreen_roots("/tmp/home", "app", user_data_dir="/tmp/home/")

  def test_other_cache_root_finding_lists_largest_entry(self):
    app_key = "aHR0cHM6Ly93d3cueW91dHViZS5jb20vdHY="
    with tempfile.TemporaryDirectory() as temp_dir:
      home = os.path.join(temp_dir, "home")
      cache_root = os.path.join(home, ".cache", "cobalt")
      os.makedirs(cache_root, exist_ok=True)
      with open(os.path.join(cache_root, "unknown.bin"), "wb") as f:
        f.write(b"z" * (300 << 10))
      jsonl = os.path.join(temp_dir, "other_cache_root.jsonl")
      tl = sf.FootprintTimeline(
          jsonl,
          package="evergreen-x64_qa",
          platform="evergreen-x64",
          cuj="mixed",
          interval_sec=1.0,
          extra_args="",
          roots=sf.evergreen_roots(home, app_key),
          table=sf.evergreen_bucket_table(app_key))
      tl.sample(0.0, sf.scan_local_entries([home]))
      tl.close()
      analysis = sf.analyze(sf.load_timeline(jsonl))
      findings = [
          f for f in analysis.findings if f.title.startswith("OtherCacheRoot:")
      ]
      self.assertEqual(len(findings), 1)
      self.assertIn("Largest:", findings[0].details[0])
      self.assertIn(".cache/cobalt/unknown.bin", findings[0].details[0])


if __name__ == "__main__":
  unittest.main()
