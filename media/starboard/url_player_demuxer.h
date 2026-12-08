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

#ifndef MEDIA_STARBOARD_URL_PLAYER_DEMUXER_H_
#define MEDIA_STARBOARD_URL_PLAYER_DEMUXER_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "media/base/demuxer.h"
#include "media/base/demuxer_stream.h"
#include "media/base/media_export.h"
#include "media/base/starboard/url_player_media_resource.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace media {

// Returns true if the URL looks like an HLS stream that the URL player
// should handle.
MEDIA_EXPORT bool IsHlsUrl(const GURL& url);

// Placeholder stream to satisfy the stream-based pipeline initialization.
// It is not sent to MojoRenderer, and Read() is never called. The platform
// player decodes the media, so the codecs are unknown; only the video size is
// known, for videoWidth/videoHeight at loadedmetadata. Owned by
// UrlPlayerDemuxer. Created and accessed on the media thread.
class MEDIA_EXPORT UrlPlayerDemuxerStream : public DemuxerStream {
 public:
  explicit UrlPlayerDemuxerStream(Type type);
  ~UrlPlayerDemuxerStream() override;

  void set_natural_size(const gfx::Size& natural_size) {
    natural_size_ = natural_size;
  }

  // DemuxerStream implementation.
  void Read(uint32_t count, ReadCB read_cb) override;
  AudioDecoderConfig audio_decoder_config() override;
  VideoDecoderConfig video_decoder_config() override;
  Type type() const override;
  bool SupportsConfigChanges() override;

 private:
  const Type type_;
  gfx::Size natural_size_{1, 1};
};

// Demuxer placeholder for URL player. Carries the media URL and exposes
// placeholder streams required by the stream-based pipeline initialization.
// Owned by PipelineImpl. Created and accessed on the media thread.
class MEDIA_EXPORT UrlPlayerDemuxer : public Demuxer,
                                      public UrlPlayerMediaResource {
 public:
  UrlPlayerDemuxer(scoped_refptr<base::SequencedTaskRunner> media_task_runner,
                   GURL url);
  ~UrlPlayerDemuxer() override;

  // MediaResource implementation.
  std::vector<raw_ptr<DemuxerStream>> GetAllStreams() override;
  UrlPlayerMediaResource* AsUrlPlayerMediaResource() override;

  // Demuxer implementation.
  std::string GetDisplayName() const override;
  DemuxerType GetDemuxerType() const override;
  void Initialize(DemuxerHost* host, PipelineStatusCallback status_cb) override;
  void AbortPendingReads() override;
  void StartWaitingForSeek(base::TimeDelta seek_time) override;
  void CancelPendingSeek(base::TimeDelta seek_time) override;
  void Seek(base::TimeDelta time, PipelineStatusCallback status_cb) override;
  bool IsSeekable() const override;
  void Stop() override;
  base::TimeDelta GetStartTime() const override;
  base::Time GetTimelineOffset() const override;
  int64_t GetMemoryUsage() const override;
  std::optional<container_names::MediaContainerName> GetContainerForMetrics()
      const override;
  void OnTracksChanged(DemuxerStream::Type track_type,
                       std::optional<MediaTrack::Id> track_id,
                       base::TimeDelta curr_time,
                       TrackChangeCB change_completed_cb) override;
  void SetPlaybackRate(double rate) override;

  // UrlPlayerMediaResource implementation.
  GURL GetMediaUrl() const override;
  void OnPlatformMetadata(base::TimeDelta duration,
                          const gfx::Size& natural_size) override;
  void OnPlatformDurationChange(base::TimeDelta duration) override;
  void OnPlatformBufferedRangesChange(base::TimeDelta start,
                                      base::TimeDelta length) override;
  void OnPlatformEncryptedMediaInitData(
      EmeInitDataType init_data_type,
      const std::vector<uint8_t>& init_data) override;
  void SetEncryptedMediaInitDataCB(EncryptedMediaInitDataCB cb) override;

 private:
  scoped_refptr<base::SequencedTaskRunner> media_task_runner_;
  raw_ptr<DemuxerHost> host_ = nullptr;
  const GURL url_;
  EncryptedMediaInitDataCB encrypted_media_init_data_cb_;
  UrlPlayerDemuxerStream audio_stream_{DemuxerStream::AUDIO};
  UrlPlayerDemuxerStream video_stream_{DemuxerStream::VIDEO};
};

}  // namespace media

#endif  // MEDIA_STARBOARD_URL_PLAYER_DEMUXER_H_
