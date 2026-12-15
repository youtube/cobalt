#!/usr/bin/env python3
#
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
"""Builds the [IMPROVED]/[REGRESSED]/[NOISE] table from android_ab_harness.py.

Everything is recomputed from the raw dumps listed in manifest.jsonl:
  * Basic YouTube TV Home Cold-Start + Exit CUJ (homefeed / wpr): in-session
    cumulative snapshot S1, plus lifecycle exit flush (S2 - S1) when .s2.txt is
    present.

For every histogram statistic (count, sum and mean; the value of a
one-sample histogram; total count and active per-bucket counts of an enum
histogram; only the mean of a periodic gauge such as Memory.* or
Browser.MainThreadsCongestion*) the report computes the paired difference
B - A (Treatment - Control) for every ABBA pair, the median difference, the
exact 95% CI of that median (binomial order statistics, distribution-free),
and the sign counts with an exact two-sided sign-test p-value. The exact CI
exists only for n >= 6 pairs: with n <= 5 even [min, max] covers the median
with probability 1 - 2/2**n < 95%, so the report shows that min-max range,
labeled "range", instead. With No-Op (A/A) pairs from the same session, it
also bootstraps a 95% CI of median(A/B diffs) - median(No-Op diffs).

Tags, checked in this order:
  * N/A: no paired data. [UNCHANGED]: every paired difference is 0.
  * [NOISE] if n <= 5 (no 95% CI of the median exists, so any other tag needs
    at least 6 pairs), if the exact 95% CI includes 0, if the No-Op-adjusted
    bootstrap CI includes 0, or if |median difference| / |median Control| is
    below --min-rel-effect (skipped when the Control median is 0).
  * Otherwise [IMPROVED] or [REGRESSED] by the statistic's better/worse
    direction, or [CHANGED] if it has none (e.g. configured cache sizes).
  * With primary rows (--primary, default: the session's primary_metrics),
    every other significant row also needs a Benjamini-Hochberg q < 0.05
    (sign test, over the phase's diagnostic rows), otherwise it is [FLAG].
    The ranked summary still lists each P0 row whose uncorrected tag is
    [REGRESSED].

Pure Python 3 (no third-party packages):
  python3 cobalt/tools/uma/experiment/android_ab_report.py \\
      --results-dir out/ab/ls --experiment ls_home65 \\
      --out out/ab/ls/ls_home65_report.md
"""

import argparse
import json
import math
import os
import random
import statistics
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
UMA_DIR = os.path.dirname(SCRIPT_DIR)
if SCRIPT_DIR not in sys.path:
  sys.path.insert(0, SCRIPT_DIR)

import android_uma_dump as uma_dump  # pylint: disable=wrong-import-position

DEFAULT_HISTOGRAM_FILE = os.path.join(UMA_DIR, 'storage_histograms.txt')

# Enum histograms: sample count (plus active named buckets) is reported.
ENUM_HISTOGRAMS = (
    'HttpCache.Pattern',
    'V8.CompileScript.CacheBehaviour',
    'LevelDBEnv.SyncResult',
    'SessionStorageContext.CommitResult',
    'LocalStorage.DatabaseOpen',
    'Cobalt.Startup.MilestoneReached',
    'Cobalt.StorageMigration.Outcome',
    'Cobalt.StorageMigration.ReadResult',
    'Cobalt.StorageMigration.CookieInjectionResult',
    'Cobalt.StorageMigration.LocalStorageInjectionResult',
    'Cobalt.StorageMigration.SentinelWriteResult',
    'Cookie.LoadProblem',
    'Cookie.CommitProblem',
    'Cobalt.LocalStorage.DatabaseOpenError',
    'Cobalt.LocalStorage.DatabaseReadError',
    'Cobalt.LocalStorage.DatabaseCommitError',
    'Cobalt.LocalStorage.DatabaseVersionMismatch',
    'Cobalt.LocalStorage.DatabaseResetReason',
    'Cobalt.LocalStorage.RecoveryEvent',
    'Cobalt.LocalStorage.DatabaseFileError.',
    'Cobalt.LocalStorage.DatabaseWipeResult',
    'Cobalt.LocalStorage.MissingCurrentFile',
    'WebCore.Scripts.V8CodeCacheMetadata.Get',
    'WebCore.Scripts.V8CodeCacheMetadata.Set',
    'Gpu.GrShaderCacheEnabled',
    'Gpu.GrShaderCacheLoadHitInCache',
    'GPU.ShaderLoadPrefixOK',
    'ServiceWorker.Database.OpenResult',
    'SimpleCache.Http.IndexFileStateOnLoad',
    'SimpleCache.Http.IndexInitializeMethod',
    'SimpleCache.Code.IndexFileStateOnLoad',
    'SimpleCache.Code.IndexInitializeMethod',
    'SiteIsolatedCodeCache.JS.Behaviour',
    'SiteIsolatedCodeCache.JS.Hit',
    'SiteIsolatedCodeCache.WASM.',
    'Cobalt.Stability.Android.SystemExitReason',
    'Cobalt.StabilityMetrics.IsNearCapacity',
    'Cobalt.Storage.OnPause.HttpServerPropertiesFlushed',
)
# Histograms where each sample is a commit, sync or error: fewer is better.
LOWER_COUNT_IS_BETTER = (
    'Cobalt.Storage.Cookie.CommitDuration',
    'Cobalt.Storage.Cookie.PendingOperationsAtCommit',
    'Cobalt.Storage.LocalStorage.CommitDuration',
    'DOMStorage.CommitSizeBytesAggregated',
    'LevelDBEnv.SyncResult',
    'SessionStorageContext.CommitResult',
    'Cookie.LoadProblem',
    'Cookie.CommitProblem',
    'Cobalt.LocalStorage.DatabaseOpenError',
    'Cobalt.LocalStorage.DatabaseReadError',
    'Cobalt.LocalStorage.DatabaseCommitError',
    'Cobalt.LocalStorage.DatabaseVersionMismatch',
    'Cobalt.LocalStorage.DatabaseResetReason',
    'Cobalt.LocalStorage.DatabaseFileError.',
    'Cobalt.LocalStorage.DatabaseWipeResult',
    'Memory.ParkableImage.Write.Size',
    'Memory.ParkableImage.Write.Latency',
    'Memory.ParkableImage.Read.Latency',
    'Memory.ParkableImage.Read.Throughput',
    'Memory.ParkableString.Decompression.Latency',
    'Memory.ParkableString.Read.Latency',
    'ServiceWorker.Database.OpenResult',
    'SimpleCache.Http.Eviction.EntryCount',
    'SimpleCache.Code.Eviction.EntryCount',
    'SimpleCache.Http.IndexRestoreTime',
    'SimpleCache.Code.IndexRestoreTime',
    'Sql.Database.Success.OpenInternalTime.',
    'Sql.Statement.ExecutionTime.',
    'Sql.vfs.SyncTime',
    'ImportantFile.WriteDuration.',
)
# Histograms where a higher value/mean/sum is an intentional improvement
# (more Code Cache kept across launches once its cap is raised to prevent
# cold-start eviction, or larger in-RAM ParkableString compression savings).
HIGHER_VALUE_IS_BETTER = (
    'SimpleCache.Code.CacheSizeOnInit',
    'Memory.Experimental.Browser2.Small.ParkableString.SavingsSize',
)
# Sums/means without a better/worse direction: batch sizes, commit delays
# (commit batching raises delays on purpose), cache sizes, configured cache
# caps (echoes of the configuration) and the volume of preloaded shaders.
NEUTRAL_VALUE = (
    'Cobalt.Storage.Cookie.PendingOperationsAtCommit',
    'DOMStorage.CommitMeasuredDelay',
    'LevelDBWrapper.CommitDelay',
    'LocalStorage.MojoSizeInKB',
    'SimpleCache.Http.CacheSizeOnInit',
    'SimpleCache.Http.MaxCacheSizeOnInit',
    'SimpleCache.Http.IndexNumEntriesOnInit',
    'SimpleCache.Code.MaxCacheSizeOnInit',
    'SimpleCache.Code.IndexNumEntriesOnInit',
    'Cobalt.Storage.DirCache.StartupTotalSizeKB',
    'Cobalt.Storage.GpuShaderCache.ConfiguredMaxSizeKB',
    'Cobalt.Storage.GpuShaderCache.LoadedEntriesCount',
    'Cobalt.Storage.GpuShaderCache.LoadedBytesKB',
    'Cobalt.StorageMigration.',
    'V8.ProduceCodeCacheMicroseconds',
    'Memory.ParkableImage.UnparkedSize.5min',
    'Memory.ParkableImage.TotalSize.5min',
    'Memory.Experimental.Browser2.Small.ParkableImage.UnparkedSize',
    'Memory.Experimental.Browser2.Small.ParkableImage.TotalSize',
    'Memory.Experimental.Browser2.Small.ParkableString.CompressedSize',
    'Memory.ParkableString.Compression.SizeKb',
)
# Periodic gauges: one sample per timer tick, so only the mean is meaningful.
# Note: Memory.ParkableImage.{Write,Read}.* are per-operation event histograms
# (not periodic gauges), so match Memory.Experimental. rather than Memory.*
SAMPLED_PREFIXES = ('Memory.Experimental.', 'Memory.Browser.', 'Memory.Total.',
                    'Browser.MainThreadsCongestion',
                    'Cobalt.Responsiveness.IOJank',
                    'Cobalt.Storage.ProcessIo.WriteRateKBPerMin')
# Smallest number of pairs with a 95% CI of the median (see exact_median_ci):
# [min, max] covers the median with probability 1 - 2 / 2**n, which is 93.75%
# at n = 5 and 96.9% at n = 6. Below MIN_PAIRS no difference is significant.
MIN_PAIRS = 6

PHASE_TITLES = {
    'warmup_1': 'Warmup Launch 1 — Transitional First Launch (W1)',
    'homefeed': 'In-Session Cold Start to Home (S1)',
    'exit_flush': 'Lifecycle Exit Flush (S2 - S1)',
}

# Enum histograms whose per-bucket sample counts are reported alongside total
# count whenever a bucket has non-zero samples in any run.
ENUM_BUCKET_NAMES = {
    'V8.CompileScript.CacheBehaviour': {
        0: 'ProduceCodeCache',
        1: 'HitIsolateCacheWhenNoCache',
        2: 'ConsumeCodeCache',
        3: 'ConsumeCodeCacheFailed',
        4: 'NoCacheBecauseInlineScript',
        5: 'NoCacheBecauseScriptTooSmall',
        6: 'NoCacheBecauseCacheTooCold',
        7: 'NoCacheNoReason',
        8: 'NoCacheBecauseNoResource',
        9: 'NoCacheBecauseInspector',
        10: 'NoCacheBecauseCachingDisabled',
        11: 'NoCacheBecauseModule',
        12: 'NoCacheBecauseStreamingSource',
        13: 'NoCacheBecauseV8Extension',
        14: 'HitIsolateCacheWhenProduceCodeCache',
        15: 'HitIsolateCacheWhenConsumeCodeCache',
        16: 'NoCacheBecauseExtensionModule',
        17: 'NoCacheBecausePacScript',
        18: 'NoCacheBecauseInDocumentWrite',
        19: 'NoCacheBecauseResourceWithNoCacheHandler',
        20: 'HitIsolateCacheWhenStreamingSource',
        21: 'NoCacheBecauseStaticCodeCache',
    },
    'WebCore.Scripts.V8CodeCacheMetadata.Get': {
        0: 'None',
        1: 'HotTimestamp',
        2: 'ColdTimestamp',
        3: 'LocalCompileHintsWithHotTimestamp',
        4: 'LocalCompileHintsWithColdTimestamp',
        5: 'CodeCache',
    },
    'WebCore.Scripts.V8CodeCacheMetadata.Set': {
        0: 'Timestamp',
        1: 'LocalCompileHintsAtFMP',
        2: 'LocalCompileHintsAtInteractive',
        3: 'CodeCache',
    },
    'HttpCache.Pattern': {
        0: 'ENTRY_UNDEFINED',
        1: 'ENTRY_OTHER',
        2: 'ENTRY_NOT_IN_CACHE',
        3: 'ENTRY_USED',
        4: 'ENTRY_VALIDATED',
        5: 'ENTRY_UPDATED',
        6: 'ENTRY_CANT_CONDITIONALIZE',
    },
    'Cobalt.LocalStorage.DatabaseResetReason': {
        0: 'Unknown',
        1: 'OpenError',
        2: 'VersionMismatch',
        3: 'ReadError',
        4: 'CommitErrorThresholdExceeded',
        5: 'MissingCurrentFile',
    },
    'Cobalt.LocalStorage.RecoveryEvent': {
        0: 'CommitErrorReopenSucceeded',
        1: 'CommitErrorReopenFailed',
    },
    'Gpu.GrShaderCacheLoadHitInCache': {
        0: 'ShaderCacheMiss',
        1: 'ShaderCacheHit',
    },
    'GPU.ShaderLoadPrefixOK': {
        0: 'ShaderPrefixMismatch',
        1: 'ShaderPrefixMatched',
    },
    'SimpleCache.Http.IndexFileStateOnLoad': {
        0: 'Corrupt',
        1: 'Stale',
        2: 'Fresh',
        3: 'FreshConcurrentUpdates',
    },
    'SimpleCache.Code.IndexFileStateOnLoad': {
        0: 'Corrupt',
        1: 'Stale',
        2: 'Fresh',
        3: 'FreshConcurrentUpdates',
    },
    'SimpleCache.Http.IndexInitializeMethod': {
        0: 'Recovered',
        1: 'Loaded',
        2: 'NewCache',
    },
    'SimpleCache.Code.IndexInitializeMethod': {
        0: 'Recovered',
        1: 'Loaded',
        2: 'NewCache',
    },
    'Cobalt.StorageMigration.Outcome': {
        0: 'FastPath',
        1: 'Skipped',
        2: 'Success',
        3: 'Failed',
        4: 'Timeout',
    },
    'Cobalt.StorageMigration.ReadResult': {
        0: 'Success',
        1: 'PartitionKeyNotDefault',
        2: 'RecordInvalid',
        3: 'SizeTooSmall',
        4: 'DeleteFailed',
        5: 'ReadMismatch',
        6: 'HeaderMismatch',
        7: 'ParseError',
    },
    'Cobalt.StorageMigration.SentinelWriteResult': {
        0: 'Success',
        1: 'EmptyPath',
        2: 'WriteFailed',
    },
}
ENUM_BUCKET_POLARITY = {
    ('V8.CompileScript.CacheBehaviour', 'ConsumeCodeCache'):
        1,
    ('V8.CompileScript.CacheBehaviour', 'HitIsolateCacheWhenNoCache'):
        1,
    ('V8.CompileScript.CacheBehaviour', 'HitIsolateCacheWhenProduceCodeCache'):
        1,
    ('V8.CompileScript.CacheBehaviour', 'HitIsolateCacheWhenConsumeCodeCache'):
        1,
    ('V8.CompileScript.CacheBehaviour', 'HitIsolateCacheWhenStreamingSource'):
        1,
    ('V8.CompileScript.CacheBehaviour', 'ProduceCodeCache'):
        -1,
    ('V8.CompileScript.CacheBehaviour', 'ConsumeCodeCacheFailed'):
        -1,
    ('WebCore.Scripts.V8CodeCacheMetadata.Get', 'CodeCache'):
        1,
    ('Gpu.GrShaderCacheLoadHitInCache', 'ShaderCacheHit'):
        1,
    ('Gpu.GrShaderCacheLoadHitInCache', 'ShaderCacheMiss'):
        -1,
    ('GPU.ShaderLoadPrefixOK', 'ShaderPrefixMismatch'):
        -1,
    ('SimpleCache.Http.IndexFileStateOnLoad', 'Fresh'):
        1,
    ('SimpleCache.Http.IndexFileStateOnLoad', 'Stale'):
        -1,
    ('SimpleCache.Http.IndexFileStateOnLoad', 'Corrupt'):
        -1,
    ('SimpleCache.Code.IndexFileStateOnLoad', 'Fresh'):
        1,
    ('SimpleCache.Code.IndexFileStateOnLoad', 'Stale'):
        -1,
    ('SimpleCache.Code.IndexFileStateOnLoad', 'Corrupt'):
        -1,
    ('SimpleCache.Http.IndexInitializeMethod', 'Loaded'):
        1,
    ('SimpleCache.Http.IndexInitializeMethod', 'Recovered'):
        -1,
    ('SimpleCache.Code.IndexInitializeMethod', 'Loaded'):
        1,
    ('SimpleCache.Code.IndexInitializeMethod', 'Recovered'):
        -1,
    ('Cobalt.StorageMigration.Outcome', 'FastPath'):
        1,
    ('Cobalt.StorageMigration.Outcome', 'Failed'):
        -1,
    ('Cobalt.StorageMigration.Outcome', 'Timeout'):
        -1,
    ('Cobalt.StorageMigration.SentinelWriteResult', 'Success'):
        1,
    ('Cobalt.StorageMigration.SentinelWriteResult', 'WriteFailed'):
        -1,
}
_BUCKET_STAT_TO_LOW = {
    label: low for mapping in ENUM_BUCKET_NAMES.values()
    for low, label in mapping.items()
}


def _matches(name: str, patterns) -> bool:
  for p in patterns:
    if p.endswith('.'):
      if name.startswith(p):
        return True
    elif name == p or name.startswith(p + '.'):
      return True
  return False


def is_enum(name: str) -> bool:
  return _matches(name, ENUM_HISTOGRAMS)


def is_sampled(name: str) -> bool:
  return name.startswith(SAMPLED_PREFIXES)


def sign_test_p(diffs: list) -> float:
  """Exact two-sided sign-test p-value (ties dropped)."""
  negative = sum(d < 0 for d in diffs)
  positive = sum(d > 0 for d in diffs)
  n = negative + positive
  if not n:
    return 1.0
  tail = sum(math.comb(n, i) for i in range(min(negative, positive) + 1))
  return min(1.0, 2 * tail / 2**n)


def exact_median_ci(values: list, alpha: float = 0.05):
  """Exact distribution-free CI of the median from order statistics.

  Returns (x_(k), x_(n+1-k)) of the sorted values for the largest k with
  P(Binomial(n, 1/2) < k) <= alpha / 2, so it covers the median with
  probability at least 1 - alpha whatever the distribution. Returns None if no
  such k exists: for alpha = 0.05 that is n <= 5, where even [min, max] covers
  the median with probability 1 - 2 / 2**n < 95%.
  """
  n = len(values)
  k, tail = 0, 0.0
  while k < n:
    p = math.comb(n, k) / 2**n
    if tail + p > alpha / 2:
      break
    tail += p
    k += 1
  if k == 0:
    return None
  ordered = sorted(values)
  return ordered[k - 1], ordered[n - k]


def bucket_low_for_stat(stat: str, name: str = ''):
  """Returns the integer bucket low value if stat is an enum bucket, or None."""
  if name in ENUM_BUCKET_NAMES:
    for low, label in ENUM_BUCKET_NAMES[name].items():
      if label == stat:
        return low
  if stat in _BUCKET_STAT_TO_LOW:
    return _BUCKET_STAT_TO_LOW[stat]
  if stat.startswith('bucket_'):
    suffix = stat.split('_', 1)[1]
    if suffix.isdigit():
      return int(suffix)
  return None


def polarity(name: str, stat: str) -> int:
  """-1 if lower is better, +1 if higher is better, 0 if neither."""
  if stat == 'count':
    return -1 if _matches(name, LOWER_COUNT_IS_BETTER) else 0
  if is_enum(name):
    if (name, stat) in ENUM_BUCKET_POLARITY:
      return ENUM_BUCKET_POLARITY[(name, stat)]
    if name == 'Cobalt.LocalStorage.DatabaseResetReason':
      return -1
    return 0
  if name == 'DOMStorage.CommitSizeBytesAggregated':
    return -1 if stat == 'sum' else 0
  if name == 'Memory.ParkableImage.Read.Throughput':
    return 1 if stat == 'mean' else 0
  if _matches(name, HIGHER_VALUE_IS_BETTER):
    return 1
  if _matches(name, NEUTRAL_VALUE):
    return 0
  return -1


def stat_value(histogram, stat: str):
  """Returns one statistic of a (possibly missing) histogram, or None."""
  count = histogram.get('count', 0) if histogram else 0
  total = histogram.get('sum', 0) if histogram else 0
  if stat == 'count':
    return count
  if stat == 'sum':
    return total
  if stat not in ('mean', 'value'):
    low = bucket_low_for_stat(stat,
                              histogram.get('name', '') if histogram else '')
    if low is not None:
      if not histogram:
        return 0
      for b in histogram.get('buckets', []):
        b_low = b.get('low', 0)
        b_high = b.get('high', b_low + 1)
        if b_low <= low < b_high:
          return b.get('count', 0)
      return 0
  if count <= 0:
    return None
  return total / count


class Bootstrap:
  """Percentile bootstrap with fixed, reusable resamples.

  Used only for the No-Op-adjusted CI (difference_ci), an extra conservative
  filter. The CI of the median difference is exact_median_ci(): for n <= 5 a
  percentile-bootstrap CI of a median is just [min, max], whose coverage is
  only 75% at n = 3.
  """

  def __init__(self, iterations: int, seed: int):
    self.iterations = iterations
    self.seed = seed
    self._indices = {}
    self._cache = {}

  def _rows(self, n: int):
    if n not in self._indices:
      rng = random.Random(self.seed * 1009 + n)
      self._indices[n] = [
          [rng.randrange(n) for _ in range(n)] for _ in range(self.iterations)
      ]
    return self._indices[n]

  def medians(self, values: list) -> list:
    key = tuple(values)
    if key not in self._cache:
      self._cache[key] = [
          statistics.median([values[i]
                             for i in row])
          for row in self._rows(len(values))
      ]
    return self._cache[key]

  def difference_ci(self, values: list, baseline: list, alpha: float = 0.05):
    """CI of median(values) - median(baseline), resampled independently."""
    a = self.medians(values)
    b = list(self.medians(baseline))
    random.Random(self.seed + 7).shuffle(b)
    return percentile_interval([x - y for x, y in zip(a, b)], alpha)


def percentile_interval(samples: list, alpha: float = 0.05):
  ordered = sorted(samples)
  last = len(ordered) - 1
  return (ordered[int(math.floor(alpha / 2 * last))],
          ordered[int(math.ceil((1 - alpha / 2) * last))])


def load_experiment(results_dir: str, experiment: str):
  """Returns (runs {(group, pair, arm): record}, pairs {(group, pair): rec})."""
  runs, pairs, prewarm, attempts = {}, {}, [], []
  with open(os.path.join(results_dir, 'manifest.jsonl'), encoding='utf-8') as f:
    for line in f:
      record = json.loads(line)
      if record.get('experiment') != experiment:
        continue
      kind = record.get('type')
      if kind == 'run':
        attempts.append(record)
        if record.get('valid'):
          runs[(record['group'], record['pair'], record['arm'])] = record
      elif kind == 'pair':
        pairs[(record['group'], record['pair'])] = record
      elif kind == 'prewarm':
        prewarm.append(record)
  return runs, pairs, attempts, prewarm


def run_phases(results_dir: str, record: dict) -> dict:
  """Returns {phase: {histogram name: histogram}} for one run."""
  dump = os.path.join(results_dir, record['dump'])
  root, ext = os.path.splitext(dump)
  phases = {}
  w1_path = f'{root}.w1{ext}'
  if os.path.exists(w1_path):
    phases['warmup_1'] = uma_dump.parse_dump(w1_path)[0]
  s1 = uma_dump.parse_dump(dump)[0]
  phases['homefeed'] = s1
  s1_path = f'{root}.s1{ext}'
  s2_path = f'{root}.s2{ext}'
  if os.path.exists(s2_path):
    base_s1 = uma_dump.parse_dump(s1_path)[0] if os.path.exists(s1_path) else s1
    s2 = uma_dump.parse_dump(s2_path)[0]
    phases['exit_flush'] = uma_dump.snapshot_delta(base_s1, s2)
  return phases


def build_pairs(results_dir: str, runs: dict, pair_records: dict,
                group: str) -> list:
  pairs = []
  numbers = sorted({p for (g, p, _) in runs if g == group})
  for number in numbers:
    a, b = runs.get((group, number, 'A')), runs.get((group, number, 'B'))
    if not a or not b:
      continue
    meta = pair_records.get((group, number), {})
    pairs.append({
        'pair': number,
        'order': meta.get('order', ''),
        'A': a,
        'B': b,
        'A_phases': run_phases(results_dir, a),
        'B_phases': run_phases(results_dir, b),
    })
  return pairs


TIER_ORDER = {'P0': 0, 'P1': 1, 'P2': 2}
TIER_LABELS = {
    'P0': 'P0 Core (UX Proxies & Cert Budgets)',
    'P1': 'P1 Mechanism',
    'P2': 'P2 Context & Covariates',
}


def parse_histogram_tiers(histogram_file: str) -> list:
  """Returns [(tier, query), ...] parsed from P0/P1/P2 section headers."""
  entries, current_tier = [], 'P2'
  if histogram_file and os.path.exists(histogram_file):
    with open(histogram_file, encoding='utf-8') as f:
      for raw in f:
        line = raw.strip()
        if not line:
          continue
        if line.startswith('#'):
          for tier in ('P0', 'P1', 'P2'):
            if line.startswith(f'# {tier}:'):
              current_tier = tier
              break
          continue
        entries.append((current_tier, line.rstrip('*')))
  return entries


def histogram_tier_lookup(histogram_file: str):
  entries = parse_histogram_tiers(histogram_file)

  def tier_of(name: str) -> str:
    for tier, query in entries:
      if uma_dump.matches_query(name, query):
        return tier
    return 'P2'

  return tier_of


def histogram_order(histogram_file: str):
  entries = parse_histogram_tiers(histogram_file)

  def key(name: str):
    for i, (tier, query) in enumerate(entries):
      if uma_dump.matches_query(name, query):
        return (TIER_ORDER.get(tier, 2), i, name)
    return (len(TIER_ORDER), len(entries), name)

  return key


def paired_values(pairs: list, phase: str, name: str, stat: str):
  a_values, b_values, diffs = [], [], []
  for pair in pairs:
    if phase not in pair['A_phases'] or phase not in pair['B_phases']:
      continue
    va = stat_value(pair['A_phases'][phase].get(name), stat)
    vb = stat_value(pair['B_phases'][phase].get(name), stat)
    if va is None or vb is None:
      continue
    a_values.append(va)
    b_values.append(vb)
    diffs.append(vb - va)
  return a_values, b_values, diffs


def tag_row(row: dict, min_rel_effect: float):
  """Returns (tag, reason) for one row; see the module docstring."""
  diffs = row['diffs']
  if not diffs:
    return 'N/A', 'no paired data'
  if all(d == 0 for d in diffs):
    return '[UNCHANGED]', ''
  ci = exact_median_ci(diffs)
  if ci is None:
    return '[NOISE]', f'n <= {MIN_PAIRS - 1}: no 95% CI of the median'
  if ci[0] <= 0 <= ci[1]:
    return '[NOISE]', 'CI includes 0'
  if row['adj_ci'] is not None and row['adj_ci'][0] <= 0 <= row['adj_ci'][1]:
    return '[NOISE]', 'No-Op-adjusted bootstrap CI includes 0'
  if row['rel'] is not None and abs(row['rel']) < min_rel_effect:
    return '[NOISE]', f'effect < {min_rel_effect:.0%}'
  if row['polarity'] == 0:
    return '[CHANGED]', 'no better/worse direction'
  improved = (row['median'] < 0) == (row['polarity'] < 0)
  return ('[IMPROVED]' if improved else '[REGRESSED]'), ''


SIGNIFICANT_TAGS = ('[IMPROVED]', '[REGRESSED]', '[CHANGED]')
FDR_Q = 0.05


def parse_primary(spec: str) -> list:
  """'[phase:]Hist[:stat]' items, comma-separated -> [(name, stat or None)]."""
  out = []
  for item in (spec or '').split(','):
    token = item.strip()
    if not token:
      continue
    prefix = ''
    first, sep, rest = token.partition(':')
    if sep and first.strip() in PHASE_TITLES:
      prefix = f'{first.strip()}:'
      token = rest.strip()
    name, _, stat = token.partition(':')
    if name.strip():
      out.append((f'{prefix}{name.strip()}', stat.strip() or None))
  return out


def is_primary(row: dict, primary: list) -> bool:
  row_phase = row.get('phase')
  for name, stat in primary:
    phase = None
    if ':' in name:
      maybe_phase, _, rest = name.partition(':')
      if maybe_phase in PHASE_TITLES:
        phase, name = maybe_phase, rest
    # ':mean' also matches a one-sample histogram's 'value' row (sum / count).
    if (phase in (None, row_phase) and row['name'] == name and
        (stat in (None, row['stat']) or
         (stat, row['stat']) == ('mean', 'value'))):
      return True
  return False


def unmatched_primary(phase_rows: dict, primary: list) -> list:
  """Returns each primary entry, as '[phase:]Hist[:stat]', matching no row."""
  all_rows = [r for rows in phase_rows.values() for r in rows]
  return [
      name + (f':{stat}' if stat else '')
      for name, stat in primary
      if not any(is_primary(r, [(name, stat)]) for r in all_rows)
  ]


def bh_qvalues(p_values: list) -> list:
  """Benjamini-Hochberg adjusted p-values, in the order of p_values."""
  m = len(p_values)
  order = sorted(range(m), key=lambda i: p_values[i])
  q_values = [1.0] * m
  running = 1.0
  for rank in range(m, 0, -1):
    i = order[rank - 1]
    running = min(running, p_values[i] * m / rank)
    q_values[i] = running
  return q_values


def apply_multiplicity(rows: list, primary: list):
  """Marks primary rows and downgrades uncorrected diagnostic findings."""
  for row in rows:
    row['primary'] = is_primary(row, primary)
    row['q'] = None
    row['uncorrected_tag'] = row['tag']
  if not primary:
    return
  tested = [
      r for r in rows
      if not r['primary'] and r['diffs'] and r['tag'] not in ('[UNCHANGED]',
                                                              'N/A')
  ]
  for row, q in zip(tested, bh_qvalues([r['sign_p'] for r in tested])):
    row['q'] = q
    if row['tag'] in SIGNIFICANT_TAGS and q >= FDR_Q:
      old_tag = row['tag']
      row['tag_reason'] = f'diagnostic, BH q={q:.2g}; uncorrected {old_tag}'
      row['tag'] = '[FLAG]'


def _enum_bucket_stats(pairs: list, phase: str, name: str) -> list:
  """Returns ordered bucket stat names with count > 0 for an enum histogram."""
  if name not in ENUM_BUCKET_NAMES:
    return []
  active_lows = set()
  for pair in pairs:
    for side in ('A_phases', 'B_phases'):
      h = pair[side].get(phase, {}).get(name)
      if not h:
        continue
      for b in h.get('buckets', []):
        if b.get('count', 0) > 0:
          active_lows.add(b.get('low', 0))
  mapping = ENUM_BUCKET_NAMES[name]
  return [mapping.get(low, f'bucket_{low}') for low in sorted(active_lows)]


def build_rows(ab_pairs: list,
               noop_pairs: list,
               phase: str,
               *,
               boot: Bootstrap,
               order_key,
               tier_of=None,
               min_rel_effect: float) -> list:
  names = set()
  max_count = {}
  all_pairs = ab_pairs + noop_pairs
  for pair in all_pairs:
    for side in ('A_phases', 'B_phases'):
      for name, h in pair[side].get(phase, {}).items():
        names.add(name)
        max_count[name] = max(max_count.get(name, 0), h.get('count', 0))
  min_count = {
      name:
          min((pair[side][phase].get(name, {}).get('count', 0)
               for pair in all_pairs
               for side in ('A_phases', 'B_phases')
               if phase in pair[side]),
              default=0) for name in names
  }
  rows = []
  for name in sorted(names, key=order_key):
    tier = tier_of(name) if tier_of else None
    if is_enum(name):
      stats = ['count'] + _enum_bucket_stats(all_pairs, phase, name)
    elif max_count.get(name, 0) <= 1:
      if min_count.get(name, 0) == 0 and max_count.get(name, 0) > 0:
        stats = ['count']
        if paired_values(ab_pairs, phase, name, 'value')[2]:
          stats.append('value')
      else:
        stats = ['value']
    elif is_sampled(name):
      stats = ['mean']
    else:
      stats = ['count', 'sum', 'mean']
    for stat in stats:
      a_values, b_values, diffs = paired_values(ab_pairs, phase, name, stat)
      noop_a, noop_b, noop_diffs = paired_values(noop_pairs, phase, name, stat)
      row = {
          'phase': phase,
          'name': name,
          'stat': stat,
          'tier': tier,
          'n': len(diffs),
          'a_values': a_values,
          'b_values': b_values,
          'diffs': diffs,
          'polarity': polarity(name, stat),
          'median': statistics.median(diffs) if diffs else None,
          'ci': exact_median_ci(diffs),
          'sign_p': sign_test_p(diffs),
          'noop_n': len(noop_diffs),
          'noop_a_values': noop_a,
          'noop_b_values': noop_b,
          'noop_diffs': noop_diffs,
          'noop_median': statistics.median(noop_diffs) if noop_diffs else None,
          'noop_ci': exact_median_ci(noop_diffs),
          'adj_ci': None,
          'rel': None,
      }
      if diffs and noop_diffs:
        row['adj_ci'] = boot.difference_ci(diffs, noop_diffs)
      if diffs:
        control = statistics.median(a_values)
        if control:
          row['rel'] = row['median'] / abs(control)
      row['tag'], row['tag_reason'] = tag_row(row, min_rel_effect)
      row['noop_tag'] = ''
      if noop_diffs:
        row['noop_tag'] = tag_row(
            {
                'diffs': noop_diffs,
                'median': row['noop_median'],
                'adj_ci': None,
                'rel': None,
                'polarity': row['polarity'],
            }, 0.0)[0]
      rows.append(row)
  return rows


def fmt(value) -> str:
  if value is None:
    return '-'
  if isinstance(value, int) or float(value).is_integer():
    return f'{int(value):,}'
  if abs(value) >= 100:
    return f'{value:,.0f}'
  if abs(value) >= 10:
    return f'{value:.1f}'
  return f'{value:.2f}'


def fmt_signed(value) -> str:
  if value is None:
    return '-'
  text = fmt(value)
  return text if text.startswith('-') or value == 0 else '+' + text


def fmt_dist(values: list) -> str:
  if not values:
    return '-'
  return (f'{fmt(statistics.median(values))} '
          f'[{fmt(min(values))}–{fmt(max(values))}]')


def fmt_ci(ci) -> str:
  return f'[{fmt_signed(ci[0])}, {fmt_signed(ci[1])}]' if ci else '-'


def fmt_median_ci(median, diffs: list, ci) -> str:
  """Δ median with its exact 95% CI, or with the labeled min-max range."""
  if not diffs:
    return '-'
  if ci is None:  # n <= 5: no 95% CI exists, show [min, max] as a range.
    return f'{fmt_signed(median)} range {fmt_ci((min(diffs), max(diffs)))}'
  return f'{fmt_signed(median)} {fmt_ci(ci)}'


def fmt_noop_ci(row: dict) -> str:
  """No-Op Δ median with its exact 95% CI ([n/a] for n <= 5)."""
  ci = fmt_ci(row['noop_ci']) if row['noop_ci'] else '[n/a]'
  return f"{fmt_signed(row['noop_median'])} {ci}"


def signs(diffs: list) -> str:
  return (f'{sum(d < 0 for d in diffs)}/{sum(d > 0 for d in diffs)}/'
          f'{sum(d == 0 for d in diffs)} (p={sign_test_p(diffs):.2g})')


def _table_row(cells: list) -> str:
  return '| ' + ' | '.join(str(c) for c in cells) + ' |'


def _row_cells(row: dict, has_noop: bool) -> list:
  name, stat, rel = row['name'], row['stat'], row['rel']
  star = '★ ' if row.get('primary') else ''
  cells = [
      f'{star}`{name}`', stat, row['n'],
      fmt_dist(row['a_values']),
      fmt_dist(row['b_values']),
      fmt_median_ci(row['median'], row['diffs'], row['ci']),
      f'{rel:+.1%}' if rel is not None else '-',
      signs(row['diffs'])
  ]
  if has_noop:
    noop_n = row['noop_n']
    cells.append(fmt_noop_ci(row) + f' (n={noop_n})' if noop_n else '-')
  tag, reason = row['tag'], row['tag_reason']
  cells.append(f'**{tag}**' + (f' ({reason})' if reason else ''))
  return cells


def row_verdict_sort_key(row: dict) -> tuple:
  """Orders rows: P0 Core -> ★ P1 -> P1 -> ★ P2 -> P2."""
  tier = row.get('tier')
  if tier is None:
    return (2, 0 if row.get('primary') else 1)
  tier_idx = TIER_ORDER.get(tier, 2)
  return (tier_idx, 0 if tier_idx == 0 else (0 if row.get('primary') else 1))


def render_phase(rows: list, phase: str, labels: tuple, has_noop: bool) -> list:
  out = [f'### {PHASE_TITLES.get(phase, phase)}', '']
  counts = {}
  for r in rows:
    counts[r['tag']] = counts.get(r['tag'], 0) + 1
  out += [
      'Tags: ' + ', '.join(f'{t} {n}' for t, n in sorted(counts.items())), ''
  ]
  header = [
      'Histogram', 'Stat', 'n', f'{labels[0]} median [min–max]',
      f'{labels[1]} median [min–max]',
      f'Δ median [exact 95% CI; n ≤ {MIN_PAIRS - 1}: min–max range]',
      f'Δ / \\|median {labels[0]}\\|', '−/+/= (sign test)'
  ]
  align = [':---', ':---', '---:', '---:', '---:', '---:', '---:', ':---:']
  if has_noop:
    header.append('No-Op Δ median [exact 95% CI]')
    align.append('---:')
  header.append('Tag')
  align.append(':---')
  out += [_table_row(header), _table_row(align)]
  for r in sorted(rows, key=row_verdict_sort_key):
    if r['tag'] not in ('[UNCHANGED]', 'N/A'):
      out.append(_table_row(_row_cells(r, has_noop)))
  unchanged = [r for r in rows if r['tag'] == '[UNCHANGED]']
  if unchanged:
    items = []
    for r in sorted(unchanged, key=row_verdict_sort_key):
      name, stat = r['name'], r['stat']
      control = fmt(statistics.median(r['a_values']))
      star = '★ ' if r.get('primary') else ''
      items.append(f'{star}`{name}` {stat} = {control}')
    out += [
        '', f'**[UNCHANGED]** ({len(unchanged)} rows, every paired Δ = 0): ' +
        ', '.join(items)
    ]
  missing = [r for r in rows if r['tag'] == 'N/A']
  if missing:
    out += [
        '', f'No paired data ({len(missing)} rows): ' +
        ', '.join('`' + r['name'] + '` ' + r['stat'] for r in missing)
    ]
  out.append('')
  return out


def render_ranked_summary(phase_rows: dict) -> list:
  """Renders a compact tier-ordered verdict summary across phases."""
  has_tiers = any(
      r.get('tier') is not None for rows in phase_rows.values() for r in rows)
  if not has_tiers:
    return []
  out = [
      '### Ranked verdict summary (`P0` Core → `P1` Mechanism → `P2` Context)',
      ''
  ]
  for tier in ('P0', 'P1', 'P2'):
    notable, regressed = [], []
    tier_total = 0
    for phase, rows in phase_rows.items():
      for r in sorted(rows, key=row_verdict_sort_key):
        if r.get('tier') != tier:
          continue
        tier_total += 1
        show = (
            r['tag'] in ('[REGRESSED]', '[IMPROVED]', '[CHANGED]', '[FLAG]') or
            (tier == 'P0' and r['tag'] not in ('[UNCHANGED]', 'N/A')) or
            (r.get('primary') and r['tag'] not in ('[UNCHANGED]', 'N/A')))
        if show:
          star = '★ ' if r.get('primary') else ''
          rel = f" ({r['rel']:+.1%})" if r.get('rel') is not None else ''
          notable.append(f"{phase}: {star}`{r['name']}` {r['stat']} "
                         f"{fmt_signed(r['median'])}{rel} {r['tag']}")
          if r.get('uncorrected_tag', r['tag']) == '[REGRESSED]':
            regressed.append(notable[-1])
    label = TIER_LABELS[tier]
    if notable:
      out.append(f'* **{label}** ({tier_total} rows): ' + '; '.join(notable))
    else:
      out.append(f'* **{label}** ({tier_total} rows): all unchanged/noise.')
    if tier == 'P0':  # Gate 1 hard blocks, even where BH made them [FLAG].
      out.append('* **P0 rows tagged [REGRESSED] before BH correction**: ' +
                 ('; '.join(regressed) or 'none') + '.')
  out.append('')
  return out


def render_noop_phase(rows: list, phase: str) -> list:
  usable = [r for r in rows if r['noop_n']]
  if not usable:
    return []
  with_ci = [r for r in usable if r['noop_ci'] is not None]
  flagged = [
      r for r in with_ci if r['noop_tag'] not in ('[UNCHANGED]', '[NOISE]')
  ]
  if with_ci:
    summary = (f'{len(flagged)} of {len(with_ci)} rows with n ≥ {MIN_PAIRS} '
               'have a No-Op exact 95% CI that excludes 0 (expected: at most '
               '5% by chance).')
    if len(with_ci) < len(usable):
      summary += (f' Rows with n ≤ {MIN_PAIRS - 1} (CI n/a): '
                  f'{len(usable) - len(with_ci)}.')
  else:
    summary = (f'No-Op CI n/a: every row has n ≤ {MIN_PAIRS - 1} No-Op pairs '
               f'(a 95% CI of the median needs n ≥ {MIN_PAIRS}).')
  out = [
      f'### No-Op noise floor: {PHASE_TITLES.get(phase, phase)}', '', summary,
      '',
      _table_row([
          'Histogram', 'Stat', 'n', 'Δ median [exact 95% CI]', 'max abs Δ',
          'max abs Δ %', 'Tag'
      ]),
      _table_row([':---', ':---', '---:', '---:', '---:', '---:', ':---'])
  ]
  for r in usable:
    if r['noop_tag'] == '[UNCHANGED]':
      continue
    max_abs = max(abs(d) for d in r['noop_diffs'])
    control = statistics.median(r['a_values']) if r['a_values'] else 0
    out.append(
        _table_row([
            '`' + r['name'] + '`', r['stat'], r['noop_n'],
            fmt_noop_ci(r),
            fmt(max_abs), f'{max_abs / abs(control):.1%}' if control else '-',
            r['noop_tag']
        ]))
  out.append('')
  return out


def _load_session(args) -> dict:
  path = os.path.join(args.results_dir, f'{args.experiment}_session.json')
  if not os.path.exists(path):
    return {}
  with open(path, encoding='utf-8') as f:
    return json.load(f)


def _pair_table(ab_pairs: list, noop_pairs: list) -> list:
  all_pairs = ab_pairs + noop_pairs
  out = [
      '',
      _table_row(['Pair', 'Order', 'Mode', 'Exit flush A / B']),
      _table_row([':---', ':---:', ':---:', ':---'])
  ]
  for p in all_pairs:
    methods = [(p[side].get('exit_flush') or {}).get('method', '-')
               for side in ('A', 'B')]
    out.append(
        _table_row([
            p['A']['group'] + ' ' + str(p['pair']), p['order'],
            p['A'].get('mode', ''), ' / '.join(methods)
        ]))
  return out


def render_report(args, data: dict) -> str:
  """data: runs, attempts, prewarm, ab_pairs, noop_pairs, phase_rows."""
  ab_pairs, noop_pairs = data['ab_pairs'], data['noop_pairs']
  labels, flags = ('A', 'B'), ('', '')
  if ab_pairs:
    first = ab_pairs[0]
    labels = (first['A'].get('label', 'A'), first['B'].get('label', 'B'))
    flags = (first['A'].get('flags', ''), first['B'].get('flags', ''))
  session = _load_session(args)
  device = session.get('device', {})
  out = [f'## A/B report: `{args.experiment}`', '']
  if ab_pairs:
    out.append(f'* Arms: **{labels[0]}** `{flags[0]}` vs **{labels[1]}** '
               f'`{flags[1]}`.')
  if device:
    name, serial = device.get('device'), device.get('serial')
    package, version = device.get('package'), device.get('version_name')
    installed = device.get('last_update_time')
    tar_sha = session.get('device_tar_sha256', '')[:16]
    started, finished = session.get('started_at'), session.get('finished_at')
    status = session.get('status')
    out.append(f'* Device: `{name}` (`{serial}`), {package} {version} '
               f'(installed {installed}); golden tar sha256 `{tar_sha}…`; '
               f'session {started} → {finished} ({status}).')
  attempts = data['attempts']
  n_runs, n_prewarm = len(data['runs']), len(data['prewarm'])
  boot_text = (f'; No-Op-adjusted CI: bootstrap {args.bootstrap} resamples, '
               f'seed {args.seed}') if noop_pairs else ''
  out.append(f'* Runs: {n_runs} valid of {len(attempts)} launches '
             f'(+{n_prewarm} discarded prewarm); '
             f'{len(ab_pairs)} A/B pairs, {len(noop_pairs)} No-Op pairs'
             f'{boot_text}.')
  if len(ab_pairs) < MIN_PAIRS:
    out.append(f'* Only {len(ab_pairs)} A/B pairs: a 95% CI of the median '
               f'needs n ≥ {MIN_PAIRS}, so no row can be significant. Use an '
               f'even number of pairs, at least {MIN_PAIRS}.')
  for a in attempts:
    if not a.get('valid'):
      run_id, attempt, reason = a['run_id'], a['attempt'], a.get('reason')
      out.append(f'  * Discarded `{run_id}` try {attempt}: {reason}')
  out += _pair_table(ab_pairs, noop_pairs)
  primary = data.get('primary') or []
  if primary:
    items = ', '.join(f'`{n}`' + (f' {s}' if s else '') for n, s in primary)
    method = (f'* Pre-registered primary rows (★): {items}. Their tags are not '
              'adjusted. Every other row is a diagnostic: a significant tag '
              'needs a Benjamini-Hochberg q < 0.05 (sign test, over the '
              "phase's diagnostic rows), otherwise it becomes [FLAG].")
  else:
    method = ('* No pre-registered primary rows: diagnostic tags are not '
              'corrected for multiple comparisons.')
  unmatched = data.get('unmatched_primary') or []
  warning = [
      '* **WARNING:** primary entries that match no row (check the phase, '
      'name and stat), so they are not ★: ' +
      ', '.join(f'`{spec}`' for spec in unmatched) + '.'
  ] if unmatched else []
  code = session.get('code', {})
  if code:
    git = code.get('git', {})
    apk = device.get('apk_sha256', {})
    apk_text = ', '.join(f'{k} `{v[:12]}…`' for k, v in sorted(apk.items()))
    commit_short = git.get('commit', '?')[:11]
    dirty_suffix = ' (dirty)' if git.get('dirty') else ''
    apk_unchanged = session.get('apk_unchanged', '?')
    out.append(f'* Provenance: harness `{commit_short}`{dirty_suffix}; '
               f'APK {apk_text}; APK unchanged during session: '
               f'{apk_unchanged}.')
  out += [
      '', method, *warning, '',
      'Δ = Treatment − Control per pair. Δ median: the median over pairs, with '
      'the exact 95% CI of the median (binomial order statistics) for n ≥ '
      f'{MIN_PAIRS}. For n ≤ {MIN_PAIRS - 1} no 95% CI exists: the bracket is '
      'the min–max range of Δ (labeled "range", not a CI) and the row is '
      f'[NOISE]. Δ / |median {labels[0]}| = Δ median ÷ |median of the '
      f'{labels[0]} values|. With No-Op pairs, a bootstrap 95% CI of '
      'median(A/B Δ) − median(No-Op Δ) must also exclude 0. Tag rules: see '
      '`android_ab_report.py --help`.', ''
  ]
  out += render_ranked_summary(data['phase_rows'])
  for phase, rows in data['phase_rows'].items():
    out += render_phase(rows, phase, labels, bool(noop_pairs))
  for phase, rows in data['phase_rows'].items():
    out += render_noop_phase(rows, phase)
  return '\n'.join(out)


def parse_args(argv=None):
  parser = argparse.ArgumentParser(
      description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
  parser.add_argument('--results-dir', required=True)
  parser.add_argument('--experiment', required=True)
  parser.add_argument('--out', help='Write the markdown report here.')
  parser.add_argument('--json', help='Write all rows as JSON here.')
  parser.add_argument('--histogram-file', default=DEFAULT_HISTOGRAM_FILE)
  parser.add_argument(
      '--bootstrap',
      type=int,
      default=10000,
      help='Bootstrap resamples for the No-Op-adjusted CI (default: 10000).')
  parser.add_argument(
      '--seed',
      type=int,
      default=20261021,
      help='Seed of the No-Op-adjusted bootstrap (default: 20261021).')
  parser.add_argument(
      '--min-rel-effect',
      type=float,
      default=0.01,
      help='Median effects smaller than this fraction of the Control median '
      'are tagged [NOISE] (default: 0.01).')
  parser.add_argument(
      '--primary',
      default=None,
      help='Pre-registered primary rows, comma-separated "Histogram" or '
      '"Histogram:stat" (default: primary_metrics from the session JSON). '
      '":mean" also matches the "value" row of a one-sample histogram. '
      'With primary rows, uncorrected diagnostic findings become [FLAG].')
  return parser.parse_args(argv)


def main(argv=None) -> int:
  args = parse_args(argv)
  runs, pair_records, attempts, prewarm = load_experiment(
      args.results_dir, args.experiment)
  if not runs:
    print(f'No valid runs for experiment {args.experiment!r}.', file=sys.stderr)
    return 1
  ab_pairs = build_pairs(args.results_dir, runs, pair_records, 'ab')
  noop_pairs = build_pairs(args.results_dir, runs, pair_records, 'noop')
  boot = Bootstrap(args.bootstrap, args.seed)
  order_key = histogram_order(args.histogram_file)
  tier_of = histogram_tier_lookup(args.histogram_file)
  phases = []
  for pair in ab_pairs + noop_pairs:
    for phase in pair['A_phases']:
      if phase not in phases:
        phases.append(phase)
  phase_rows = {
      phase:
          build_rows(
              ab_pairs,
              noop_pairs,
              phase,
              boot=boot,
              order_key=order_key,
              tier_of=tier_of,
              min_rel_effect=args.min_rel_effect) for phase in phases
  }
  primary_spec = args.primary
  if primary_spec is None:
    primary_spec = ','.join(_load_session(args).get('primary_metrics') or [])
  primary = parse_primary(primary_spec)
  for rows in phase_rows.values():
    apply_multiplicity(rows, primary)
  unmatched = unmatched_primary(phase_rows, primary)
  report = render_report(
      args, {
          'runs': runs,
          'attempts': attempts,
          'prewarm': prewarm,
          'ab_pairs': ab_pairs,
          'noop_pairs': noop_pairs,
          'phase_rows': phase_rows,
          'primary': primary,
          'unmatched_primary': unmatched,
      })
  if args.out:
    with open(args.out, 'w', encoding='utf-8') as f:
      f.write(report + '\n')
    print(f'Wrote {args.out}')
  else:
    print(report)
  if unmatched:
    print('WARNING: primary entries that match no row (check the phase, name '
          'and stat): ' + ', '.join(unmatched))
  if args.json:
    with open(args.json, 'w', encoding='utf-8') as f:
      json.dump(phase_rows, f, indent=1)
  return 0


if __name__ == '__main__':
  sys.exit(main())
