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

#include "cobalt/media/audio/cobalt_audio_renderer_sink.h"

#include <cstddef>
#include <string>
#include <utility>

#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/metrics/histogram_tester.h"
#include "base/test/test_simple_task_runner.h"
#include "cobalt/media/audio/audio_helpers.h"
#include "cobalt/media/audio/fake_starboard_audio_sink_api.h"
#include "cobalt/media/audio/starboard_audio_sink_api.h"
#include "media/base/fake_audio_render_callback.h"
#include "media/base/starboard/sbmedia_histograms.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace media {
namespace {

// Returns the number of samples recorded in histogram |name|.
size_t GetTotalCount(const base::HistogramTester& histogram_tester,
                     const std::string& name) {
  size_t count = 0;
  for (const base::Bucket& bucket : histogram_tester.GetAllSamples(name)) {
    count += bucket.count;
  }
  return count;
}

// Unless a test passes a sink task runner, CobaltAudioRendererSink creates and
// destroys its Starboard audio sink on the calling thread, before Start(),
// Flush() and Stop() return.
class CobaltAudioRendererSinkTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_EQ(fake_starboard_audio_sink_api_.live_sink_count(), 0);
  }

  scoped_refptr<CobaltAudioRendererSink> CreateInitializedSink(
      scoped_refptr<base::SequencedTaskRunner> sink_task_runner = nullptr) {
    auto sink = base::MakeRefCounted<CobaltAudioRendererSink>(
        std::move(sink_task_runner), &fake_starboard_audio_sink_api_);
    sink->Initialize(GetPreferredOutputParameters().output_params(),
                     &render_callback_);
    return sink;
  }

  FakeStarboardAudioSinkApi fake_starboard_audio_sink_api_;
  // Never asked to render, as FakeStarboardAudioSinkApi doesn't invoke the
  // sink's callbacks.
  FakeAudioRenderCallback render_callback_{/*step=*/0.1,
                                           kStandardOutputSampleRate};
  base::HistogramTester histogram_tester_;
};

TEST_F(CobaltAudioRendererSinkTest, RecordsSbAudioSinkCreateLatency) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  EXPECT_EQ(
      fake_starboard_audio_sink_api_.get_min_buffer_size_in_frames_count(), 1);
  EXPECT_EQ(fake_starboard_audio_sink_api_.create_count(), 1);
  // Which of the two histograms the sample lands in depends on whether an
  // earlier test in the same process already created a sink.
  EXPECT_EQ(GetTotalCount(histogram_tester_, kSbAudioSinkCreateHistogram) +
                GetTotalCount(histogram_tester_,
                              kSbAudioSinkCreateSubsequentHistogram),
            1u);

  sink->Stop();
  EXPECT_EQ(fake_starboard_audio_sink_api_.destroy_count(), 1);
}

// Only the first sink creation in the process is recorded in the base
// histogram; any later one is recorded in the ".Subsequent" variant.
TEST_F(CobaltAudioRendererSinkTest, RecordsLaterCreationsAsSubsequent) {
  constexpr size_t kCreateCount = 2;
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  // Destroys the sink and creates another one.
  sink->Flush();
  EXPECT_EQ(fake_starboard_audio_sink_api_.create_count(),
            static_cast<int>(kCreateCount));

  // At most one creation can be the first in the process, so all the others
  // are recorded as subsequent.
  const size_t first_call_count =
      GetTotalCount(histogram_tester_, kSbAudioSinkCreateHistogram);
  EXPECT_LE(first_call_count, 1u);
  EXPECT_EQ(
      GetTotalCount(histogram_tester_, kSbAudioSinkCreateSubsequentHistogram),
      kCreateCount - first_call_count);

  sink->Stop();
}

TEST_F(CobaltAudioRendererSinkTest, RecordsGetMinBufferSizeInFramesLatency) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 1);

  sink->Stop();
  // Stop() doesn't query the buffer size again.
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 1);
}

TEST_F(CobaltAudioRendererSinkTest, StopRecordsSbAudioSinkDestroyLatency) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 0);

  sink->Stop();
  EXPECT_EQ(fake_starboard_audio_sink_api_.destroy_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 1);
}

// Flush() destroys the Starboard sink and creates another one, without querying
// the buffer size again.
TEST_F(CobaltAudioRendererSinkTest, FlushRecordsSbAudioSinkDestroyLatency) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  sink->Flush();
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 1);
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 1);

  sink->Stop();
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 2);
}

TEST_F(CobaltAudioRendererSinkTest,
       DestroyingStartedSinkRecordsSbAudioSinkDestroyLatency) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Start();
  // Releasing the last reference destroys the Starboard sink.
  sink.reset();
  EXPECT_EQ(fake_starboard_audio_sink_api_.destroy_count(), 1);
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 1);
}

TEST_F(CobaltAudioRendererSinkTest, NothingRecordedWithoutStarboardSink) {
  scoped_refptr<CobaltAudioRendererSink> sink = CreateInitializedSink();

  sink->Flush();
  sink->Stop();
  sink.reset();
  EXPECT_EQ(fake_starboard_audio_sink_api_.create_count(), 0);
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 0);
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 0);
}

// With a sink task runner, the Starboard calls, and so the samples, happen when
// the posted tasks run.
TEST_F(CobaltAudioRendererSinkTest, RecordsLatencyWhenSinkTasksRun) {
  auto sink_task_runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  scoped_refptr<CobaltAudioRendererSink> sink =
      CreateInitializedSink(sink_task_runner);

  sink->Start();
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 0);
  sink_task_runner->RunPendingTasks();
  histogram_tester_.ExpectTotalCount(
      kSbAudioSinkGetMinBufferSizeInFramesHistogram, 1);

  sink->Stop();
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 0);
  sink_task_runner->RunPendingTasks();
  histogram_tester_.ExpectTotalCount(kSbAudioSinkDestroyHistogram, 1);
}

}  // namespace
}  // namespace media
