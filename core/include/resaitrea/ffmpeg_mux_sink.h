// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_FFMPEG_MUX_SINK_H
#define RESAITREA_FFMPEG_MUX_SINK_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "resaitrea/queued_sink.h"

namespace resaitrea {

// Muxes encoded video packets into any libavformat output: RTMP/RTMPS, MP4, MKV,
// MPEG-TS, ... The muxer is inferred from the URL unless `format` is set.
//
// Only packets whose stream index matches `video_stream_index` and whose media
// kind is Video are written; other packets are accepted and ignored, so a hub
// carrying audio too does not need a second sink per output.
struct FFmpegMuxConfig {
  std::string url;     // rtmp://host/app/key, rtmps://..., /path/recording.mkv
  std::string format;  // optional muxer override: "flv", "mp4", "matroska", ...
  std::string video_codec = "h264";
  int video_stream_index = 0;
  // EncodedPacket timestamps are expressed in this time base (1/1000 = ms).
  int time_base_num = 1;
  int time_base_den = 1000;
  std::size_t max_queue = 128;
  // Codec extradata (SPS/PPS for H.264). Required by MP4/FLV; optional for
  // MPEG-TS, which also carries parameter sets in-band.
  std::vector<std::uint8_t> extradata;
  // Extra muxer/protocol options, e.g. {"rw_timeout", "5000000"}.
  std::vector<std::pair<std::string, std::string>> options;
};

class FFmpegMuxSink final : public QueuedSink {
 public:
  explicit FFmpegMuxSink(FFmpegMuxConfig config);
  ~FFmpegMuxSink() override;

  // Opens the output and writes the container header. On failure `error`
  // receives a human readable message and the sink stays closed.
  bool start(std::string* error = nullptr) override;

  // Drains the queue, writes the trailer and closes the output.
  void stop() override;

  [[nodiscard]] bool is_open() const;
  [[nodiscard]] std::string last_error() const;
  [[nodiscard]] const std::string& url() const;

 protected:
  bool send_one(const PacketPtr& packet) override;
  void on_worker_stopped() override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace resaitrea

#endif  // RESAITREA_FFMPEG_MUX_SINK_H
