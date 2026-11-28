// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/ffmpeg_mux_sink.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

#include "resaitrea/encoded_packet.h"

namespace resaitrea {
namespace {

std::string av_error(int code) {
  char buffer[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(code, buffer, sizeof(buffer));
  return std::string(buffer);
}

}  // namespace

struct FFmpegMuxSink::Impl {
  explicit Impl(FFmpegMuxConfig cfg) : config(std::move(cfg)) {}

  FFmpegMuxConfig config;
  AVFormatContext* format = nullptr;
  AVStream* stream = nullptr;
  AVRational packet_time_base{1, 1000};
  std::atomic<bool> open{false};
  mutable std::mutex mutex;
  std::string error;
};

FFmpegMuxSink::FFmpegMuxSink(FFmpegMuxConfig config)
    : QueuedSink("ffmpeg:" + config.url, config.max_queue),
      impl_(std::make_unique<Impl>(std::move(config))) {}

FFmpegMuxSink::~FFmpegMuxSink() { stop(); }

const std::string& FFmpegMuxSink::url() const { return impl_->config.url; }

bool FFmpegMuxSink::is_open() const { return impl_->open.load(); }

std::string FFmpegMuxSink::last_error() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->error;
}

bool FFmpegMuxSink::start(std::string* error) {
  if (impl_->format != nullptr) {
    return true;
  }
  if (impl_->config.url.empty()) {
    if (error != nullptr) {
      *error = "ffmpeg sink requires a url";
    }
    return false;
  }

  const auto fail = [&](const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->error = message;
    }
    if (impl_->format != nullptr) {
      if (impl_->format->pb != nullptr) {
        avio_closep(&impl_->format->pb);
      }
      avformat_free_context(impl_->format);
      impl_->format = nullptr;
    }
    impl_->stream = nullptr;
    impl_->open.store(false);
    return false;
  };

  // Muxing only needs the codec id, not an encoder: the "h264" encoder does not
  // exist in stock FFmpeg builds, but the descriptor always does.
  const AVCodecDescriptor* descriptor =
      avcodec_descriptor_get_by_name(impl_->config.video_codec.c_str());
  if (descriptor == nullptr) {
    return fail("unknown video codec: " + impl_->config.video_codec);
  }

  const char* format_name =
      impl_->config.format.empty() ? nullptr : impl_->config.format.c_str();
  int ret = avformat_alloc_output_context2(&impl_->format, nullptr, format_name,
                                           impl_->config.url.c_str());
  if (ret < 0 || impl_->format == nullptr) {
    return fail("cannot allocate output context: " + av_error(ret));
  }

  impl_->stream = avformat_new_stream(impl_->format, nullptr);
  if (impl_->stream == nullptr) {
    return fail("cannot create output stream");
  }

  AVCodecParameters* par = impl_->stream->codecpar;
  par->codec_type = AVMEDIA_TYPE_VIDEO;
  par->codec_id = descriptor->id;
  impl_->stream->time_base = AVRational{impl_->config.time_base_num,
                                        impl_->config.time_base_den};
  impl_->packet_time_base = impl_->stream->time_base;

  if (!impl_->config.extradata.empty()) {
    const std::size_t size = impl_->config.extradata.size();
    par->extradata = static_cast<std::uint8_t*>(
        av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
    if (par->extradata == nullptr) {
      return fail("cannot allocate extradata");
    }
    std::memcpy(par->extradata, impl_->config.extradata.data(), size);
    par->extradata_size = static_cast<int>(size);
  }

  if ((impl_->format->oformat->flags & AVFMT_NOFILE) == 0) {
    AVDictionary* io_options = nullptr;
    for (const auto& [key, value] : impl_->config.options) {
      av_dict_set(&io_options, key.c_str(), value.c_str(), 0);
    }
    ret = avio_open2(&impl_->format->pb, impl_->config.url.c_str(),
                     AVIO_FLAG_WRITE, nullptr, &io_options);
    av_dict_free(&io_options);
    if (ret < 0) {
      return fail("cannot open output: " + av_error(ret));
    }
  }

  AVDictionary* mux_options = nullptr;
  for (const auto& [key, value] : impl_->config.options) {
    av_dict_set(&mux_options, key.c_str(), value.c_str(), 0);
  }
  ret = avformat_write_header(impl_->format, &mux_options);
  av_dict_free(&mux_options);
  if (ret < 0) {
    return fail("cannot write header: " + av_error(ret));
  }

  impl_->open.store(true);
  start_worker();
  return true;
}

void FFmpegMuxSink::stop() {
  stop_worker();
  on_worker_stopped();
}

void FFmpegMuxSink::on_worker_stopped() {
  if (impl_->format == nullptr) {
    return;
  }
  if (impl_->open.load()) {
    av_write_trailer(impl_->format);
  }
  if (impl_->format->pb != nullptr) {
    avio_closep(&impl_->format->pb);
  }
  avformat_free_context(impl_->format);
  impl_->format = nullptr;
  impl_->stream = nullptr;
  impl_->open.store(false);
}

bool FFmpegMuxSink::send_one(const PacketPtr& packet) {
  if (!impl_->open.load() || impl_->format == nullptr) {
    return false;
  }
  if (packet->media_kind() != MediaKind::Video ||
      packet->stream_index() != impl_->config.video_stream_index) {
    return true;  // not this output's stream: accepted and ignored
  }

  AVPacket* av_packet = av_packet_alloc();
  if (av_packet == nullptr) {
    return false;
  }
  const int alloc_ret = av_new_packet(av_packet, static_cast<int>(packet->size()));
  if (alloc_ret < 0) {
    av_packet_free(&av_packet);
    return false;
  }
  if (packet->size() > 0) {
    std::memcpy(av_packet->data, packet->data(), packet->size());
  }
  av_packet->pts = packet->pts();
  av_packet->dts = packet->dts();
  av_packet->flags = packet->is_keyframe() ? AV_PKT_FLAG_KEY : 0;
  av_packet->stream_index = 0;
  av_packet_rescale_ts(av_packet, impl_->packet_time_base,
                       impl_->stream->time_base);

  const int ret = av_interleaved_write_frame(impl_->format, av_packet);
  av_packet_free(&av_packet);
  if (ret < 0) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->error = "write failed: " + av_error(ret);
    return false;
  }
  return true;
}

}  // namespace resaitrea
