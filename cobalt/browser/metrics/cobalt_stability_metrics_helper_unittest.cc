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

#include <array>
#include <atomic>
#include <optional>
#include <string>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/memory_mapped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/metrics/histogram.h"
#include "base/metrics/histogram_samples.h"
#include "base/metrics/persistent_histogram_allocator.h"
#include "base/metrics/persistent_memory_allocator.h"
#include "base/metrics/statistics_recorder.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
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
    inspect_allocator.MergeHistogramFinalDeltaToStatisticsRecorder(
        h.get(), /*name_override=*/"");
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
       GetStabilityPmaMidpointDelay_HalvesAndClamps) {
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Minutes(5)), base::Seconds(150));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Minutes(10)), base::Minutes(5));

  // Lower clamp at 30 s.
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::TimeDelta()), base::Seconds(30));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Seconds(-10)),
            base::Seconds(30));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Seconds(10)), base::Seconds(30));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Seconds(59)), base::Seconds(30));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Seconds(60)), base::Seconds(30));

  // Upper clamp at 30 m.
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Minutes(60)), base::Minutes(30));
  EXPECT_EQ(GetStabilityPmaMidpointDelay(base::Hours(2)), base::Minutes(30));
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
       LocalPmaFlush_RoundTripWithDeduplicationEnabled) {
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

  ASSERT_TRUE(WriteStabilityPmaSnapshot(allocator));
  std::optional<int64_t> written_size = base::GetFileSize(prior_file);
  ASSERT_TRUE(written_size.has_value());
  EXPECT_GT(*written_size, 0);
  EXPECT_LT(*written_size, 128 * 1024);
  EXPECT_EQ(*written_size % base::PersistentMemoryAllocator::kAllocAlignment,
            0u);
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
       LocalPmaFlush_RoundTripWithDeduplicationDisabled) {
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

  ASSERT_TRUE(WriteStabilityPmaSnapshot(allocator));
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
       StabilityPmaFlushController_IgnoresStartupLogCreatedWithoutClose) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000850), /*pid=*/9000);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  {
    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Initial startup OpenNewLog() calls OnDidCreateMetricsLog() without a
    // preceding ProvideCurrentSessionData() close; it must neither delete nor
    // arm a midpoint timer.
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Even if a snapshot is already on disk, an unmatched OnMetricsLogClosed()
    // must not delete it or arm a midpoint timer.
    controller.RequestFlush();
    task_environment.RunUntilIdle();
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_MidpointDeleteOnUploadAndStopAndFlush) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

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

  {
    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Closing the initial UMA log arms a one-shot midpoint timer (5 m / 2 =
    // 150 s) without writing during startup.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(149));
    EXPECT_FALSE(base::PathExists(pma_file));

    // At +150 s, the one-shot midpoint flush writes the snapshot.
    task_environment.FastForwardBy(base::Seconds(1));
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    // Without another log close, the timer does not repeat.
    task_environment.FastForwardBy(base::Minutes(10));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    // Closing the next UMA log consumes sample 10, deletes the stale on-disk
    // snapshot, and preserves MEMORY_INITIALIZED in live RAM so later snapshots
    // remain mergeable.
    controller.OnMetricsLogCloseStarted();
    ASSERT_TRUE(histogram->SnapshotDelta());
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));
    EXPECT_EQ(allocator->memory_allocator()->GetMemoryState(),
              base::PersistentMemoryAllocator::MEMORY_INITIALIZED);

    // Next midpoint flush writes post-upload sample 20 to a fresh snapshot.
    histogram->Add(20);
    task_environment.FastForwardBy(base::Seconds(150));
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 2);

    // StopAndFlush() persists final sample 30 once and ignores subsequent
    // calls (including log-close notifications that must not delete it).
    histogram->Add(30);
    controller.StopAndFlush();
    task_environment.RunUntilIdle();
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 3);

    controller.RequestFlush();
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    controller.StopAndFlush();
    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 3);
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Verify the later snapshot merges cleanly (not skipped as MEMORY_DELETED)
  // and contains only post-upload samples (20 and 30, not already-logged 10).
  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 1, 1);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.FlushControllerSamples");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(10), 0);
  EXPECT_EQ(samples->GetCount(20), 1);
  EXPECT_EQ(samples->GetCount(30), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_FlushDuringLogCloseOverwritesStaleSnapshot) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000950), /*pid=*/9010);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FlushDuringLogClose", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(10);

  {
    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Start an async log close, then flush while sample 10 is still unlogged.
    controller.OnMetricsLogCloseStarted();
    controller.RequestFlush();
    task_environment.RunUntilIdle();
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    // Async SnapshotDeltasAndFinalizeLog() consumes sample 10; a new sample 20
    // arrives before OnDidCreateMetricsLog() fires.
    ASSERT_TRUE(histogram->SnapshotDelta());
    histogram->Add(20);

    // OnMetricsLogClosed() must overwrite the mid-close snapshot rather than
    // deleting it or leaving stale pre-snapshot sample 10 on disk.
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 2);
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 1);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.FlushDuringLogClose");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(10), 0);
  EXPECT_EQ(samples->GetCount(20), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_CoalescedFlushBeatsQueuedDeleteViaFlushGen) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000975), /*pid=*/9011);
  base::FilePath saved_snapshot =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700000976), /*pid=*/9012);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.CoalescedBeatsDelete", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(10);

  {
    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Queue Flush #1 (flush_gen_ = 1, flush_pending_ = true) without running
    // the background queue yet.
    controller.RequestFlush();

    // Complete a log close while Flush #1 is still queued -> posts
    // DeleteStaleSnapshot(expected_flush_gen = 1) right behind RunFlush.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));

    // A second flush arrives before RunFlush runs: it bumps flush_gen_ to 2
    // before exchanging flush_pending_, coalescing into the queued RunFlush.
    histogram->Add(30);
    controller.RequestFlush();

    // Draining executes the single coalesced RunFlush (writing sample 30) and
    // then DeleteStaleSnapshot(1), which sees flush_gen_ == 2 != 1 and skips
    // unlinking the fresh snapshot.
    task_environment.RunUntilIdle();
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);
    ASSERT_TRUE(base::CopyFile(pma_file, saved_snapshot));

    // A subsequent clean log close with no intervening flush matches
    // flush_gen_ == 2 and deletes pma_file.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.CoalescedBeatsDelete");
  ASSERT_TRUE(merged);
  std::unique_ptr<base::HistogramSamples> samples = merged->SnapshotSamples();
  EXPECT_EQ(samples->GetCount(10), 1);
  EXPECT_EQ(samples->GetCount(30), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_PauseResumeAndPreload) {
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

  {
    // Preloaded (initially_paused = true) sessions do not arm the midpoint
    // timer on log close until focused.
    StabilityPmaFlushController controller(
        /*initially_paused=*/true,
        base::SequencedTaskRunner::GetCurrentDefault());
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Focusing arms the one-shot midpoint timer (5 m / 2 = 150 s).
    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Seconds(149));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    ASSERT_TRUE(base::PathExists(pma_file));

    // Log close deletes the stale snapshot and re-arms the 150 s timer;
    // pausing mid-window stops the timer so backgrounded sessions do not write.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(100));
    controller.OnAppPaused();
    histogram->Add(22);
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Log closes occurring while paused update the midpoint delay (6 m / 2 =
    // 180 s) without arming the timer.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(6));
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Resuming arms the one-shot timer with the latest 180 s midpoint delay.
    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Seconds(179));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    ASSERT_TRUE(base::PathExists(pma_file));

    // OnMetricsLogCloseStarted() cancels an armed midpoint timer until the
    // matching OnMetricsLogClosed() completes.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(100));
    controller.OnMetricsLogCloseStarted();
    task_environment.FastForwardBy(base::Minutes(5));
    EXPECT_FALSE(base::PathExists(pma_file));
  }

  {
    // A preloaded session resumed before any UMA log has closed does not arm a
    // timer until the first log closes.
    StabilityPmaFlushController early_resume(
        /*initially_paused=*/true,
        base::SequencedTaskRunner::GetCurrentDefault());
    early_resume.OnAppResumed();
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    histogram->Add(33);
    early_resume.OnMetricsLogCloseStarted();
    early_resume.OnMetricsLogClosed(base::Minutes(5));
    task_environment.FastForwardBy(base::Seconds(150));
    ASSERT_TRUE(base::PathExists(pma_file));
  }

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
  // PostMainMessageLoopRun() calls StopAndFlush(), then ThreadPool::Shutdown()
  // runs (~TaskEnvironment) before PostDestroyThreads() destroys the
  // controller.
  std::unique_ptr<StabilityPmaFlushController> controller;
  {
    base::test::TaskEnvironment task_environment;
    controller = std::make_unique<StabilityPmaFlushController>();
    controller->StopAndFlush();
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
       WriteStabilityPmaSnapshot_ConcurrentAllocationsMergeCleanly) {
  base::test::TaskEnvironment task_environment;
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001200), /*pid=*/9004);
  base::FilePath mid_snapshot =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001201), /*pid=*/9005);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  static int run_id = 0;
  const std::string prefix =
      "Cobalt.Test.Concurrent." + base::NumberToString(++run_id) + ".";

  // Seed initial histograms so the allocator starts partially populated.
  for (int i = 0; i < 5; ++i) {
    base::HistogramBase* h = base::LinearHistogram::FactoryGet(
        prefix + "Seed." + base::NumberToString(i), 1, 100, 100,
        base::HistogramBase::kUmaTargetedHistogramFlag);
    ASSERT_TRUE(h);
    h->Add(i + 1);
  }

  constexpr int kWriterThreads = 3;
  std::array<base::WaitableEvent, kWriterThreads> writers_started;
  std::array<base::WaitableEvent, kWriterThreads> writers_done;
  std::atomic<bool> stop_writing{false};
  for (int t = 0; t < kWriterThreads; ++t) {
    base::ThreadPool::PostTask(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](int thread_idx, base::WaitableEvent* started,
               base::WaitableEvent* done, std::atomic<bool>* stop,
               std::string hist_prefix) {
              for (int i = 0; i < 30 && !stop->load(std::memory_order_relaxed);
                   ++i) {
                base::HistogramBase* h = base::LinearHistogram::FactoryGet(
                    hist_prefix + "T" + base::NumberToString(thread_idx) + "." +
                        base::NumberToString(i),
                    1, 100, 100,
                    base::HistogramBase::kUmaTargetedHistogramFlag);
                if (h) {
                  h->Add((i % 50) + 1);
                }
                if (i == 2) {
                  started->Signal();
                }
              }
              started->Signal();
              done->Signal();
            },
            t, &writers_started[t], &writers_done[t], &stop_writing, prefix));
  }

  for (auto& started : writers_started) {
    started.Wait();
  }
  // Flush while `used() < size()` and multiple writers allocate and invoke
  // MakeIterable() concurrently.
  EXPECT_LT(allocator->used(), allocator->size());
  bool captured_mid_snapshot = false;
  for (int i = 0; i < 6; ++i) {
    if (WriteStabilityPmaSnapshot(allocator) && !captured_mid_snapshot) {
      std::optional<int64_t> mid_size = base::GetFileSize(pma_file);
      ASSERT_TRUE(mid_size.has_value());
      EXPECT_GT(*mid_size, 0);
      EXPECT_LE(*mid_size, 128 * 1024);
      EXPECT_EQ(*mid_size % base::PersistentMemoryAllocator::kAllocAlignment,
                0u);
      ASSERT_TRUE(base::CopyFile(pma_file, mid_snapshot));
      captured_mid_snapshot = true;
    }
  }
  EXPECT_TRUE(captured_mid_snapshot);
  stop_writing.store(true, std::memory_order_relaxed);
  for (auto& done : writers_done) {
    done.Wait();
  }
  ASSERT_TRUE(WriteStabilityPmaSnapshot(allocator));
  EXPECT_LT(allocator->used(), allocator->size());

  base::GlobalHistogramAllocator::ReleaseForTesting();

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kMergedAndDeleted, 2);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 2, 1);

  base::HistogramBase* seed0 =
      base::StatisticsRecorder::FindHistogram(prefix + "Seed.0");
  ASSERT_TRUE(seed0);
  EXPECT_GE(seed0->SnapshotSamples()->GetCount(1), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       ClearOtherStabilityMetricsPmaFiles_DetectsMidIterationCorruption) {
  base::HistogramTester histogram_tester;
  base::FilePath prior_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001300), /*pid=*/9006);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(prior_file);

  base::HistogramBase* h1 = base::Histogram::FactoryGet(
      "Cobalt.Test.TruncatedPmaFirst", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(h1);
  h1->Add(10);
  const size_t truncated_size =
      allocator->used() &
      ~(base::PersistentMemoryAllocator::kAllocAlignment - 1);

  // Allocate a second histogram past `truncated_size` so h1's `next` link
  // points beyond the truncated file boundary.
  base::HistogramBase* h2 = base::Histogram::FactoryGet(
      "Cobalt.Test.TruncatedPmaSecond", 1, 100, 10,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(h2);
  h2->Add(20);

  ASSERT_TRUE(WriteStabilityPmaSnapshot(allocator));
  base::GlobalHistogramAllocator::ReleaseForTesting();

  {
    base::File f(prior_file, base::File::FLAG_OPEN | base::File::FLAG_WRITE);
    ASSERT_TRUE(f.IsValid());
    ASSERT_TRUE(f.SetLength(static_cast<int64_t>(truncated_size)));
  }

  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  EXPECT_FALSE(base::PathExists(prior_file));
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFileAction",
      StabilityPmaFileAction::kCorruptOrUnacceptableDeleted, 1);
  histogram_tester.ExpectUniqueSample(
      "Cobalt.StabilityMetrics.PriorPmaFilesMergedCount", 0, 1);
}

TEST_F(
    CobaltStabilityMetricsHelperTest,
    StabilityPmaFlushController_DisableRecordingDeletesStaleWithoutRearming) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001400), /*pid=*/9007);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FlushControllerDisableRecording", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(5);

  {
    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Initial log close arms the 150 s midpoint timer and writes a snapshot.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.FastForwardBy(base::Seconds(150));
    ASSERT_TRUE(base::PathExists(pma_file));

    // Mirror MetricsService::DisableRecording(): OnRecordingDisabled(), then
    // ProvideCurrentSessionData(), then OnDidCreateMetricsLog(). The stale
    // snapshot must be deleted without arming another midpoint flush.
    controller.OnMetricsRecordingDisabled();
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Pause/resume while recording remains disabled must not arm the timer.
    controller.OnAppPaused();
    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));

    // Re-enabling recording while foregrounded re-arms the 150 s midpoint.
    controller.OnMetricsRecordingEnabled();
    task_environment.FastForwardBy(base::Seconds(149));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(base::PathExists(pma_file));

    // Disabling recording mid-window cancels a pending midpoint timer.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(100));
    controller.OnMetricsRecordingDisabled();
    task_environment.FastForwardBy(base::Minutes(10));
    EXPECT_FALSE(base::PathExists(pma_file));
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();
}

TEST_F(CobaltStabilityMetricsHelperTest,
       GetStabilityPmaParamOverrides_DefaultsAndClamps) {
  // Feature disabled or params unset -> default upload-driven midpoint mode.
  EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), std::nullopt);
  EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), std::nullopt);

  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeature(
        features::kCobaltStabilityPmaPeriodicFlush);
    EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), std::nullopt);
    EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), std::nullopt);
  }

  // Negative and zero values disable overrides.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "-5"},
         {features::kCobaltStabilityPmaFlushIntervalSec.name, "0"}});
    EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), std::nullopt);
    EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), std::nullopt);
  }

  // Lower bounds clamp to 5 s (initial) and 10 s (periodic).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "1"},
         {features::kCobaltStabilityPmaFlushIntervalSec.name, "5"}});
    EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), base::Seconds(5));
    EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), base::Seconds(10));
  }

  // In-range values pass through verbatim.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "15"},
         {features::kCobaltStabilityPmaFlushIntervalSec.name, "60"}});
    EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), base::Seconds(15));
    EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), base::Seconds(60));
  }

  // Upper bounds clamp to 5 m (initial) and 30 m (periodic).
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "999"},
         {features::kCobaltStabilityPmaFlushIntervalSec.name, "9999"}});
    EXPECT_EQ(GetStabilityPmaInitialFlushDelay(), base::Minutes(5));
    EXPECT_EQ(GetStabilityPmaFixedFlushInterval(), base::Minutes(30));
  }
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_InitialFlushDelayEarlyCrashAndPreload) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001500), /*pid=*/9008);
  base::FilePath crash_copy =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001501), /*pid=*/9009);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.InitialFlushDelayEarlyCrash", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(12);

  // 1. Foreground launch with 10 s initial flush delay fires before any log
  // close, protecting early crashes; subsequent Log #1 close deletes the stale
  // snapshot and arms the normal 150 s midpoint timer.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "10"}});

    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    task_environment.FastForwardBy(base::Seconds(9));
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(1));
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);
    ASSERT_TRUE(base::CopyFile(pma_file, crash_copy));

    // One-shot: does not fire again without a log close.
    task_environment.FastForwardBy(base::Seconds(30));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    // Log #1 close deletes stale initial snapshot and arms 150 s midpoint.
    controller.OnMetricsLogCloseStarted();
    ASSERT_TRUE(histogram->SnapshotDelta());
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(149));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(base::PathExists(pma_file));
    ASSERT_TRUE(base::DeleteFile(pma_file));
  }

  // 2. Initial flush delay longer than Log #1 close (30 s > 21 s) survives Log
  // #1 close and persists post-Log-#1 deltas before the 150 s midpoint.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "30"}});

    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    task_environment.FastForwardBy(base::Seconds(21));
    EXPECT_FALSE(base::PathExists(pma_file));
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(8));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(base::PathExists(pma_file));
    ASSERT_TRUE(base::DeleteFile(pma_file));
  }

  // 3. Preloaded (initially_paused = true) sessions wait until resumed, and
  // disabling metrics recording prevents arming the initial flush timer.
  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaInitialFlushDelaySec.name, "10"}});

    StabilityPmaFlushController controller(
        /*initially_paused=*/true,
        base::SequencedTaskRunner::GetCurrentDefault());

    task_environment.FastForwardBy(base::Minutes(5));
    EXPECT_FALSE(base::PathExists(pma_file));

    controller.OnMetricsRecordingDisabled();
    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Minutes(5));
    EXPECT_FALSE(base::PathExists(pma_file));

    controller.OnMetricsRecordingEnabled();
    task_environment.FastForwardBy(base::Seconds(9));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(base::PathExists(pma_file));
    ASSERT_TRUE(base::DeleteFile(pma_file));
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();

  // Verify the early-crash snapshot captured at t = 10 s merges cleanly.
  ClearOtherStabilityMetricsPmaFiles(metrics_dir(), kExpectedAllocatorName,
                                     /*current_pid=*/9999);
  base::HistogramBase* merged = base::StatisticsRecorder::FindHistogram(
      "Cobalt.Test.InitialFlushDelayEarlyCrash");
  ASSERT_TRUE(merged);
  EXPECT_EQ(merged->SnapshotSamples()->GetCount(12), 1);
}

TEST_F(CobaltStabilityMetricsHelperTest,
       StabilityPmaFlushController_FixedFlushIntervalRepeatsBetweenUploads) {
  base::test::TaskEnvironment task_environment{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  base::HistogramTester histogram_tester;

  base::FilePath pma_file =
      base::GlobalHistogramAllocator::ConstructFilePathForUploadDir(
          metrics_dir(), kExpectedAllocatorName,
          base::Time::FromTimeT(1700001600), /*pid=*/9013);

  base::GlobalHistogramAllocator::CreateWithLocalMemory(128 * 1024, 1,
                                                        kExpectedAllocatorName);
  auto* allocator = base::GlobalHistogramAllocator::Get();
  ASSERT_TRUE(allocator);
  allocator->SetPersistentLocation(pma_file);

  base::HistogramBase* histogram = base::LinearHistogram::FactoryGet(
      "Cobalt.Test.FixedFlushInterval", 1, 100, 100,
      base::HistogramBase::kUmaTargetedHistogramFlag);
  ASSERT_TRUE(histogram);
  histogram->Add(42);

  {
    base::test::ScopedFeatureList feature_list;
    feature_list.InitAndEnableFeatureWithParameters(
        features::kCobaltStabilityPmaPeriodicFlush,
        {{features::kCobaltStabilityPmaFlushIntervalSec.name, "30"}});

    StabilityPmaFlushController controller(
        /*initially_paused=*/false,
        base::SequencedTaskRunner::GetCurrentDefault());

    // Without a log close (e.g. unsampled cohort), no periodic writes occur.
    task_environment.FastForwardBy(base::Minutes(5));
    EXPECT_FALSE(base::PathExists(pma_file));

    // After Log #1 closes, flushes repeat every 30 s within the 5 m upload
    // window instead of firing only once at the 150 s midpoint.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    task_environment.FastForwardBy(base::Seconds(29));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    ASSERT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 1);

    task_environment.FastForwardBy(base::Seconds(60));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 3);

    // Log #2 close deletes the stale snapshot and resets the 30 s timer.
    controller.OnMetricsLogCloseStarted();
    controller.OnMetricsLogClosed(base::Minutes(5));
    task_environment.RunUntilIdle();
    EXPECT_FALSE(base::PathExists(pma_file));

    // Pausing stops repeating flushes; resuming restarts the 30 s interval.
    task_environment.FastForwardBy(base::Seconds(15));
    controller.OnAppPaused();
    task_environment.FastForwardBy(base::Minutes(5));
    EXPECT_FALSE(base::PathExists(pma_file));

    controller.OnAppResumed();
    task_environment.FastForwardBy(base::Seconds(29));
    EXPECT_FALSE(base::PathExists(pma_file));
    task_environment.FastForwardBy(base::Seconds(1));
    EXPECT_TRUE(base::PathExists(pma_file));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 4);

    // Disabling metrics recording stops further repeating flushes.
    controller.OnMetricsRecordingDisabled();
    task_environment.FastForwardBy(base::Minutes(5));
    histogram_tester.ExpectTotalCount(
        "ImportantFile.WriteDuration.PersistentHistogramAllocator", 4);
  }

  base::GlobalHistogramAllocator::ReleaseForTesting();
}

}  // namespace
}  // namespace cobalt
