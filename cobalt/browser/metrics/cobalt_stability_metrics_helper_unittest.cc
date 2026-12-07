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

#include "cobalt/browser/metrics/cobalt_stability_metrics_helper.h"

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/memory_mapped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/metrics/histogram.h"
#include "base/metrics/histogram_samples.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/metrics/persistent_memory_allocator.h"
#include "base/metrics/statistics_recorder.h"
#include "base/process/process_handle.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/scoped_feature_list.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "cobalt/browser/features.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace cobalt {
namespace {

constexpr char kExpectedAllocatorName[] = "BrowserStabilityMetrics";

class CobaltStabilityMetricsHelperTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_dir_.CreateUniqueTempDir());
    feature_list_.InitAndEnableFeature(
        features::kCobaltStabilityMetricsDeduplication);
  }

  const base::FilePath& metrics_dir() const { return temp_dir_.GetPath(); }

  base::ScopedTempDir temp_dir_;
  base::test::ScopedFeatureList feature_list_;
};

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_MergesAndDeletesFiles) {
  base::HistogramTester histogram_tester;
  base::Time stamp = base::Time::FromTimeT(1700000000);
  base::ProcessId prior_pid = 1234;
  base::ProcessId current_pid = 5678;

  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, prior_pid);

  // Create a PMA file containing a histogram sample using
  // GlobalHistogramAllocator.
  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      prior_file, 64 * 1024, 1, kExpectedAllocatorName));
  ASSERT_TRUE(base::GlobalHistogramAllocator::Get());
  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.PriorSessionSample", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(42);
  // Release the global allocator so the file is unmapped and can be operated
  // on.
  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Create a corrupt PMA file.
  base::FilePath corrupt_pma = metrics_dir().AppendASCII("corrupt.pma");
  ASSERT_TRUE(base::WriteFile(corrupt_pma, "invalid pma data"));

  // Create a non-PMA file.
  base::FilePath non_pma = metrics_dir().AppendASCII("keep_me.txt");
  ASSERT_TRUE(base::WriteFile(non_pma, "leave untouched"));

  // Create a current PID file.
  base::FilePath current_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, current_pid);
  ASSERT_TRUE(base::WriteFile(current_file, "current"));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     current_pid);

  // Verify prior PMA and corrupt PMA files are deleted.
  EXPECT_FALSE(base::PathExists(prior_file));
  EXPECT_FALSE(base::PathExists(corrupt_pma));
  // Verify active PMA file for current PID is preserved.
  EXPECT_TRUE(base::PathExists(current_file));

  // Verify non-PMA file is preserved.
  EXPECT_TRUE(base::PathExists(non_pma));

  // Verify the histogram sample from prior session was merged into
  // StatisticsRecorder.
  base::HistogramBase* merged =
      base::StatisticsRecorder::FindHistogram("Cobalt.Test.PriorSessionSample");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(42), 1);

  histogram_tester.ExpectBucketCount(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kInvalidFileNameDeleted, 1);
  histogram_tester.ExpectBucketCount(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 1, 1);

  // When called with kNullProcessId, current_file is also cleared.
  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     base::kNullProcessId);
  EXPECT_FALSE(base::PathExists(current_file));
  histogram_tester.ExpectBucketCount(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kCorruptOrUnacceptableDeleted, 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_HandlesEmptyAndNonExistentDirs) {
  base::FilePath non_existent = metrics_dir().AppendASCII("non_existent_dir");
  EXPECT_NO_FATAL_FAILURE(ClearOtherStabilityMetricsPmaFiles(
      non_existent, kExpectedAllocatorName, /*current_pid=*/100));

  base::FilePath empty_dir = metrics_dir().AppendASCII("empty_dir");
  ASSERT_TRUE(base::CreateDirectory(empty_dir));
  EXPECT_NO_FATAL_FAILURE(ClearOtherStabilityMetricsPmaFiles(
      empty_dir, kExpectedAllocatorName, /*current_pid=*/100));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_DeletesMismatchedAndInvalidPids) {
  base::Time stamp = base::Time::FromTimeT(1700000000);

  // Mismatched allocator name .pma file
  base::FilePath mismatched_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), "UnrelatedAllocator", stamp, 1234);
  ASSERT_TRUE(base::WriteFile(mismatched_file, "some data"));

  // Zero PID .pma file
  base::FilePath zero_pid_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, 0);
  ASSERT_TRUE(base::WriteFile(zero_pid_file, "some data"));

  // Malformed / negative PID .pma file
  base::FilePath negative_pid_file =
      metrics_dir().AppendASCII("BrowserStabilityMetrics-65550000--1.pma");
  ASSERT_TRUE(base::WriteFile(negative_pid_file, "some data"));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/5678);

  EXPECT_FALSE(base::PathExists(mismatched_file));
  EXPECT_FALSE(base::PathExists(zero_pid_file));
  EXPECT_FALSE(base::PathExists(negative_pid_file));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_DeletesZeroByteAndTruncatedPmaFiles) {
  base::Time stamp = base::Time::FromTimeT(1700000000);

  // 0-byte validly named .pma file
  base::FilePath zero_byte_pma =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, 1234);
  ASSERT_TRUE(base::WriteFile(zero_byte_pma, ""));

  // Truncated header (e.g. 10 bytes) .pma file
  base::FilePath truncated_pma =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, 1235);
  ASSERT_TRUE(base::WriteFile(truncated_pma, "short_junk"));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/5678);

  EXPECT_FALSE(base::PathExists(zero_byte_pma));
  EXPECT_FALSE(base::PathExists(truncated_pma));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_MergesMultiplePriorSessions) {
  base::Time stamp1 = base::Time::FromTimeT(1700000100);
  base::Time stamp2 = base::Time::FromTimeT(1700000200);
  base::ProcessId prior_pid1 = 2001;
  base::ProcessId prior_pid2 = 2002;

  base::FilePath f1 =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp1, prior_pid1);
  base::FilePath f2 =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp2, prior_pid2);

  // Write histogram 1 in f1
  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      f1, 64 * 1024, 1, kExpectedAllocatorName));
  base::HistogramBase* h1 = base::Histogram::FactoryGet(
      "Cobalt.Test.MultiSessionA", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(h1);
  h1->Add(10);
  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Write histogram 2 in f2
  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      f2, 64 * 1024, 2, kExpectedAllocatorName));
  base::HistogramBase* h2 = base::Histogram::FactoryGet(
      "Cobalt.Test.MultiSessionB", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(h2);
  h2->Add(20);
  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);

  EXPECT_FALSE(base::PathExists(f1));
  EXPECT_FALSE(base::PathExists(f2));

  base::HistogramBase* merged1 =
      base::StatisticsRecorder::FindHistogram("Cobalt.Test.MultiSessionA");
  ASSERT_TRUE(merged1);
  EXPECT_EQ(merged1->SnapshotSamples()->GetCount(10), 1);

  base::HistogramBase* merged2 =
      base::StatisticsRecorder::FindHistogram("Cobalt.Test.MultiSessionB");
  ASSERT_TRUE(merged2);
  EXPECT_EQ(merged2->SnapshotSamples()->GetCount(20), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       GetTotalStabilityMetricsPmaDirSizeBytes_CountsOnlyPmaFiles) {
  EXPECT_EQ(GetTotalStabilityMetricsPmaDirSizeBytes(metrics_dir()), 0);

  base::FilePath pma1 = metrics_dir().AppendASCII("test1.pma");
  base::FilePath pma2 = metrics_dir().AppendASCII("test2.pma");
  base::FilePath txt = metrics_dir().AppendASCII("test.txt");

  ASSERT_TRUE(base::WriteFile(pma1, std::string(100, 'a')));
  ASSERT_TRUE(base::WriteFile(pma2, std::string(200, 'b')));
  ASSERT_TRUE(base::WriteFile(txt, std::string(500, 'c')));

  EXPECT_EQ(GetTotalStabilityMetricsPmaDirSizeBytes(metrics_dir()), 300);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       EnsurePmaDirectoryBudget_UnderBudget_NoPruning) {
  base::Time stamp = base::Time::FromTimeT(1700000000);
  base::FilePath f1 =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, 1001);
  ASSERT_TRUE(base::WriteFile(f1, std::string(128 * 1024, 'x')));

  // Total existing = 128 KB, adding 128 KB, budget = 512 KB -> OK, no pruning.
  EXPECT_TRUE(EnsurePmaDirectoryBudget(metrics_dir(), kExpectedAllocatorName,
                                       512 * 1024, 128 * 1024));
  EXPECT_TRUE(base::PathExists(f1));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       EnsurePmaDirectoryBudget_OverBudget_PrunesOldestFirst) {
  base::Time stamp_old = base::Time::FromTimeT(1700000000);
  base::Time stamp_mid = base::Time::FromTimeT(1700000100);
  base::Time stamp_new = base::Time::FromTimeT(1700000200);

  base::FilePath f_old =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp_old, 1001);
  base::FilePath f_mid =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp_mid, 1002);
  base::FilePath f_new =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp_new, 1003);

  // 3 files of 128 KB each = 384 KB
  ASSERT_TRUE(base::WriteFile(f_old, std::string(128 * 1024, 'x')));
  ASSERT_TRUE(base::WriteFile(f_mid, std::string(128 * 1024, 'y')));
  ASSERT_TRUE(base::WriteFile(f_new, std::string(128 * 1024, 'z')));

  // Budget is 384 KB total. Adding 128 KB would make it 512 KB > 384 KB.
  // Oldest file (f_old) should be pruned.
  EXPECT_TRUE(EnsurePmaDirectoryBudget(metrics_dir(), kExpectedAllocatorName,
                                       384 * 1024, 128 * 1024));

  EXPECT_FALSE(base::PathExists(f_old));
  EXPECT_TRUE(base::PathExists(f_mid));
  EXPECT_TRUE(base::PathExists(f_new));
  EXPECT_EQ(GetTotalStabilityMetricsPmaDirSizeBytes(metrics_dir()), 256 * 1024);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       EnsurePmaDirectoryBudget_DeletesCorruptAndMismatchedPmaFiles) {
  base::FilePath corrupt_pma = metrics_dir().AppendASCII("invalid_file.pma");
  ASSERT_TRUE(base::WriteFile(corrupt_pma, "garbage"));

  base::Time stamp = base::Time::FromTimeT(1700000000);
  base::FilePath mismatched_pma =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), "OtherAllocator", stamp, 1001);
  ASSERT_TRUE(base::WriteFile(mismatched_pma, "other data"));

  EXPECT_TRUE(EnsurePmaDirectoryBudget(metrics_dir(), kExpectedAllocatorName,
                                       512 * 1024, 128 * 1024));

  EXPECT_FALSE(base::PathExists(corrupt_pma));
  EXPECT_FALSE(base::PathExists(mismatched_pma));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       EnsurePmaDirectoryBudget_RejectsWhenSingleFileExceedsMax) {
  EXPECT_FALSE(EnsurePmaDirectoryBudget(metrics_dir(), kExpectedAllocatorName,
                                        512 * 1024, 1024 * 1024));
}

TEST_F(
    CobaltStabilityMetricsHelperTest,
    ClearOtherStabilityMetricsPmaFiles_ConsumesSamplesAndMarksDeletedToPreventDoubleMerge) {
  base::Time stamp = base::Time::FromTimeT(1700000300);
  base::ProcessId prior_pid = 3001;
  base::ProcessId current_pid = 9999;

  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, prior_pid);

  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      prior_file, 64 * 1024, 1, kExpectedAllocatorName));
  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.NoDoubleMerge", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(77);
  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Keep a read-only mapping open to inspect the underlying PMA state after
  // ClearOtherStabilityMetricsPmaFiles unlinks the path.
  auto inspect_mapped = std::make_unique<base::MemoryMappedFile>();
  ASSERT_TRUE(inspect_mapped->Initialize(prior_file,
                                         base::MemoryMappedFile::READ_ONLY));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     current_pid);
  EXPECT_FALSE(base::PathExists(prior_file));

  base::HistogramBase* merged =
      base::StatisticsRecorder::FindHistogram("Cobalt.Test.NoDoubleMerge");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(77), 1);

  // Verify the PMA header was marked MEMORY_DELETED and its unlogged samples
  // were atomically consumed via SnapshotDelta() so a second reader or
  // mid-merge crash can never re-merge the same samples.
  auto inspect_mem = std::make_unique<base::FilePersistentMemoryAllocator>(
      std::move(inspect_mapped), 0, 0, std::string_view(),
      base::FilePersistentMemoryAllocator::kReadOnly);
  EXPECT_EQ(inspect_mem->GetMemoryState(),
            base::PersistentMemoryAllocator::MEMORY_DELETED);

  base::PersistentHistogramAllocator inspect_allocator(std::move(inspect_mem));
  base::PersistentHistogramAllocator::Iterator iter(&inspect_allocator);
  while (auto h = iter.GetNext()) {
    inspect_allocator.MergeHistogramFinalDeltaToStatisticsRecorder(h.get());
  }
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(77), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_SkipsAlreadyMarkedDeletedPmaFile) {
  base::HistogramTester histogram_tester;
  base::Time stamp = base::Time::FromTimeT(1700000400);
  base::ProcessId prior_pid = 4001;

  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, prior_pid);

  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      prior_file, 64 * 1024, 1, kExpectedAllocatorName));
  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.AlreadyDeletedPmaSample", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(55);
  base::GlobalHistogramAllocator::Get()->memory_allocator()->SetMemoryState(
      base::PersistentMemoryAllocator::MEMORY_DELETED);
  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  EXPECT_FALSE(base::PathExists(prior_file));

  // Sample should NOT be merged because the file was already marked deleted.
  EXPECT_EQ(base::StatisticsRecorder::FindHistogram(
                "Cobalt.Test.AlreadyDeletedPmaSample"),
            nullptr);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kAlreadyMarkedDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 0, 1);
}

TEST_F(
    CobaltStabilityMetricsHelperTest,
    ClearOtherStabilityMetricsPmaFiles_DeduplicationFeatureDisabledUsesReadOnlyMerge) {
  base::test::ScopedFeatureList feature_list;
  feature_list.InitAndDisableFeature(
      features::kCobaltStabilityMetricsDeduplication);

  base::HistogramTester histogram_tester;
  base::Time stamp = base::Time::FromTimeT(1700000500);
  base::ProcessId prior_pid = 5001;

  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName, stamp, prior_pid);

  ASSERT_TRUE(base::GlobalHistogramAllocator::CreateWithFile(
      prior_file, 64 * 1024, 1, kExpectedAllocatorName));
  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.LegacyControlMergeSample", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(88);
  base::GlobalHistogramAllocator::ReleaseForTesting();

  auto inspect_mapped = std::make_unique<base::MemoryMappedFile>();
  ASSERT_TRUE(inspect_mapped->Initialize(prior_file,
                                         base::MemoryMappedFile::READ_ONLY));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  EXPECT_FALSE(base::PathExists(prior_file));

  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.LegacyControlMergeSample");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(88), 1);

  // In legacy control mode, the PMA header is not mutated to MEMORY_DELETED.
  auto inspect_mem = std::make_unique<base::FilePersistentMemoryAllocator>(
      std::move(inspect_mapped), 0, 0, std::string_view(),
      base::FilePersistentMemoryAllocator::kReadOnly);
  EXPECT_NE(inspect_mem->GetMemoryState(),
            base::PersistentMemoryAllocator::MEMORY_DELETED);

  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 1, 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       GetStabilityPmaFlushInterval_DefaultAndClamped) {
  EXPECT_EQ(GetStabilityPmaFlushInterval(), base::Seconds(300));

  {
    base::test::ScopedFeatureList params_list;
    params_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{"CobaltStabilityPmaPeriodicFlush_interval_sec", "5"}});
    EXPECT_EQ(GetStabilityPmaFlushInterval(), base::Seconds(30));
  }

  {
    base::test::ScopedFeatureList params_list;
    params_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{"CobaltStabilityPmaPeriodicFlush_interval_sec", "99999"}});
    EXPECT_EQ(GetStabilityPmaFlushInterval(), base::Seconds(3600));
  }

  {
    base::test::ScopedFeatureList params_list;
    params_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{"CobaltStabilityPmaPeriodicFlush_interval_sec", "120"}});
    EXPECT_EQ(GetStabilityPmaFlushInterval(), base::Seconds(120));
  }
}

TEST_F(CobaltStabilityMetricsHelperTest,
       FlushStabilityPmaIfChanged_SkipsNoOpAndWritesOnlyOnChange) {
  std::optional<size_t> last_hash;
  EXPECT_FALSE(FlushStabilityPmaIfChanged(nullptr, &last_hash));

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);

  // No persistent location configured yet -> returns false.
  EXPECT_FALSE(FlushStabilityPmaIfChanged(allocator, &last_hash));
  EXPECT_FALSE(last_hash.has_value());

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000600), /*pid=*/6001);
  allocator->SetPersistentLocation(pma_file);

  // First flush writes only used() bytes (< 128 KiB) atomically.
  EXPECT_TRUE(FlushStabilityPmaIfChanged(allocator, &last_hash));
  EXPECT_TRUE(last_hash.has_value());
  ASSERT_TRUE(base::PathExists(pma_file));
  std::optional<int64_t> initial_size = base::GetFileSize(pma_file);
  ASSERT_TRUE(initial_size.has_value());
  EXPECT_GT(*initial_size, 0);
  EXPECT_LT(*initial_size, 128 * 1024);

  // Immediate second flush with no mutations is skipped.
  EXPECT_FALSE(FlushStabilityPmaIfChanged(allocator, &last_hash));

  // Explicit forced flush writes even when contents match the cached hash.
  EXPECT_TRUE(
      FlushStabilityPmaIfChanged(allocator, &last_hash, /*force=*/true));
  EXPECT_FALSE(FlushStabilityPmaIfChanged(allocator, &last_hash));

  // Mutating a histogram inside the PMA triggers a flush.
  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.PeriodicFlushMutation", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(33);
  EXPECT_TRUE(FlushStabilityPmaIfChanged(allocator, &last_hash));
  EXPECT_FALSE(FlushStabilityPmaIfChanged(allocator, &last_hash));

  base::GlobalHistogramAllocator::ReleaseForTesting();
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_DeletesOrphanedTempFiles) {
  base::FilePath orphaned_temp = metrics_dir().Append(
      base::FormatTemporaryFileName(FILE_PATH_LITERAL("abc123")));
  ASSERT_TRUE(base::WriteFile(orphaned_temp, "partial atomic write"));

  base::FilePath unrelated = metrics_dir().AppendASCII("keep_me.txt");
  ASSERT_TRUE(base::WriteFile(unrelated, "leave untouched"));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);

  EXPECT_FALSE(base::PathExists(orphaned_temp));
  EXPECT_TRUE(base::PathExists(unrelated));
}

TEST_F(CobaltStabilityMetricsHelperTest,
       FlushStabilityPmaIfChanged_RoundTripWithDeduplicationEnabled) {
  base::HistogramTester histogram_tester;
  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000700), /*pid=*/7001);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(prior_file);

  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.LocalPmaRoundTripDedupOn", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(21);

  std::optional<size_t> last_hash;
  ASSERT_TRUE(FlushStabilityPmaIfChanged(allocator, &last_hash));
  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  EXPECT_FALSE(base::PathExists(prior_file));

  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.LocalPmaRoundTripDedupOn");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(21), 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 1, 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       FlushStabilityPmaIfChanged_RoundTripWithDeduplicationDisabled) {
  base::test::ScopedFeatureList disable_dedup;
  disable_dedup.InitAndDisableFeature(
      features::kCobaltStabilityMetricsDeduplication);

  base::HistogramTester histogram_tester;
  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000800), /*pid=*/8001);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(prior_file);

  base::HistogramBase* histogram = base::Histogram::FactoryGet(
      "Cobalt.Test.LocalPmaRoundTripDedupOff", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(64);

  std::optional<size_t> last_hash;
  ASSERT_TRUE(FlushStabilityPmaIfChanged(allocator, &last_hash));
  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  EXPECT_FALSE(base::PathExists(prior_file));

  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.LocalPmaRoundTripDedupOff");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(64), 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 1, 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_InitialPeriodicPauseAndFinalFlush) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000900), /*pid=*/9001);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FlushControllerSamples", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(10);

  StabilityPmaFlushController controller(
      allocator, kInitialStabilityPmaFlushDelay, base::Seconds(300),
      base::SequencedTaskRunner::GetCurrentDefault());
  controller.Start();

  // Before +15 s, no file has been written (cold-start 0-10 s stays
  // write-free).
  task_environment.FastForwardBy(base::Seconds(14));
  EXPECT_FALSE(base::PathExists(pma_file));

  // At +15 s, initial flush writes the snapshot.
  task_environment.FastForwardBy(base::Seconds(1));
  EXPECT_TRUE(base::PathExists(pma_file));

  // Simulate pause with coalesced back-to-back requests after a new sample.
  histogram->Add(20);
  controller.RequestFlush();
  controller.RequestFlush();
  task_environment.RunUntilIdle();

  // Add another sample and verify periodic 300 s timer flushes it.
  histogram->Add(30);
  task_environment.FastForwardBy(base::Seconds(300));

  // Add a final sample and verify StopTimerAndRequestFinalFlush persists it.
  histogram->Add(40);
  controller.StopTimerAndRequestFinalFlush();
  task_environment.RunUntilIdle();

  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Verify every flushed sample (10, 20, 30, 40) survives in the .pma file.
  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.FlushControllerSamples");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(10), 1);
  EXPECT_EQ(samples->GetCount(20), 1);
  EXPECT_EQ(samples->GetCount(30), 1);
  EXPECT_EQ(samples->GetCount(40), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_PauseResumeAndTimerReset) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001000), /*pid=*/9002);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FlushControllerPauseResume", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(11);

  StabilityPmaFlushController controller(
      allocator, kInitialStabilityPmaFlushDelay, base::Seconds(300),
      base::SequencedTaskRunner::GetCurrentDefault());
  controller.Start();

  // Initial flush at +15 s.
  task_environment.FastForwardBy(base::Seconds(15));
  ASSERT_TRUE(base::PathExists(pma_file));

  // Pause stops the periodic timer so backgrounded sessions do not write.
  controller.OnAppPaused();
  histogram->Add(22);
  task_environment.FastForwardBy(base::Seconds(900));

  // Delete the initial file and advance mock time to confirm no periodic write
  // recreates it while paused.
  ASSERT_TRUE(base::DeleteFile(pma_file));
  task_environment.FastForwardBy(base::Seconds(600));
  EXPECT_FALSE(base::PathExists(pma_file));

  // Resume restarts the 300 s periodic countdown.
  controller.OnAppResumed();
  task_environment.FastForwardBy(base::Seconds(299));
  EXPECT_FALSE(base::PathExists(pma_file));

  // An explicit flush at t = 299 s writes immediately and resets the 300 s
  // countdown so no redundant timer tick fires 1 s later.
  controller.RequestFlush();
  task_environment.RunUntilIdle();
  ASSERT_TRUE(base::PathExists(pma_file));
  ASSERT_TRUE(base::DeleteFile(pma_file));
  histogram->Add(33);
  task_environment.FastForwardBy(base::Seconds(299));
  EXPECT_FALSE(base::PathExists(pma_file));
  task_environment.FastForwardBy(base::Seconds(1));
  EXPECT_TRUE(base::PathExists(pma_file));

  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.FlushControllerPauseResume");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(11), 1);
  EXPECT_EQ(samples->GetCount(22), 1);
  EXPECT_EQ(samples->GetCount(33), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_BlockShutdownCompletesFinalFlush) {
  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001100), /*pid=*/9003);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FlushControllerBlockShutdown", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(77);

  // Mirror BrowserMainLoop::ShutdownThreadsAndCleanUp():
  // PostMainMessageLoopRun() calls StopTimerAndRequestFinalFlush(), then
  // ThreadPool::Shutdown() runs (~TaskEnvironment) before PostDestroyThreads()
  // destroys the controller.
  std::unique_ptr<StabilityPmaFlushController> controller;
  {
    base::test::TaskEnvironment task_environment;
    controller = std::make_unique<StabilityPmaFlushController>(
        allocator, kInitialStabilityPmaFlushDelay, base::Seconds(300));
    controller->Start();
    controller->StopTimerAndRequestFinalFlush();
  }
  controller.reset();

  base::GlobalHistogramAllocator::ReleaseForTesting();
  ASSERT_TRUE(base::PathExists(pma_file));

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.FlushControllerBlockShutdown");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(77), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_ExitFlushCoalescesWithPauseAndFallback) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001200), /*pid=*/9004);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  StabilityPmaFlushController controller(
      allocator, kInitialStabilityPmaFlushDelay, base::Seconds(300),
      base::SequencedTaskRunner::GetCurrentDefault());
  controller.Start();

  // Case 1: h5vcc.system.exit() -> moveTaskToBack() -> onPause() within 50 ms.
  // The delayed exit fallback must be cancelled by OnAppPaused() so only the
  // single post-pause RequestFlush() writes to disk.
  controller.RequestExitFlush();
  task_environment.FastForwardBy(base::Milliseconds(50));
  EXPECT_FALSE(base::PathExists(pma_file));

  controller.OnAppPaused();
  task_environment.FastForwardBy(kExitStabilityPmaFlushDelay);
  EXPECT_FALSE(base::PathExists(pma_file));

  controller.RequestFlush();
  task_environment.RunUntilIdle();
  EXPECT_TRUE(base::PathExists(pma_file));
  histogram_tester.ExpectTotalCount(
      "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

  // Case 2: RequestFlush() during early pause marks initial flush complete so
  // OnAppResumed() uses the 300 s periodic interval rather than 15 s.
  ASSERT_TRUE(base::DeleteFile(pma_file));
  controller.OnAppResumed();
  task_environment.FastForwardBy(kInitialStabilityPmaFlushDelay);
  EXPECT_FALSE(base::PathExists(pma_file));

  // Case 3: h5vcc.system.exit() when no onPause() follows (e.g., kNoExit or
  // already backgrounded) flushes once after kExitStabilityPmaFlushDelay.
  controller.RequestExitFlush();
  task_environment.FastForwardBy(kExitStabilityPmaFlushDelay -
                                 base::Milliseconds(1));
  EXPECT_FALSE(base::PathExists(pma_file));
  task_environment.FastForwardBy(base::Milliseconds(1));
  EXPECT_TRUE(base::PathExists(pma_file));
  histogram_tester.ExpectTotalCount(
      "ImportantFile.WriteDuration.PersistentHistogramAllocator", 2);

  base::GlobalHistogramAllocator::ReleaseForTesting();
}

}  // namespace
}  // namespace cobalt
