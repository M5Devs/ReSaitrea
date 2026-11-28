// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/c_api.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "resaitrea/encoded_packet.h"
#include "resaitrea/packet_hub.h"
#include "resaitrea/packet_sink.h"

#if defined(RESAITREA_HAS_WEBSOCKET)
#include "resaitrea/websocket_transport.h"
#define RS_HAS_WS 1
#else
#define RS_HAS_WS 0
#endif

using resaitrea::AdaptiveScheduler;
using resaitrea::EncodedPacket;
using resaitrea::MediaKind;
using resaitrea::PacketHub;
using resaitrea::PacketPtr;
using resaitrea::PayloadBuffer;

struct rs_packet {
  std::atomic<int> refs{1};
  PacketPtr ptr;
};

namespace {

// The handle currently being published on this thread. Sinks receive that same
// handle, so a Kotlin/OBS sink can retain it without any payload copy.
thread_local const rs_packet* t_publishing = nullptr;

MediaKind to_media_kind(rs_media_kind kind) {
  switch (kind) {
    case RS_MEDIA_AUDIO:
      return MediaKind::Audio;
    case RS_MEDIA_DATA:
      return MediaKind::Data;
    case RS_MEDIA_VIDEO:
    default:
      return MediaKind::Video;
  }
}

rs_media_kind from_media_kind(MediaKind kind) {
  switch (kind) {
    case MediaKind::Audio:
      return RS_MEDIA_AUDIO;
    case MediaKind::Data:
      return RS_MEDIA_DATA;
    case MediaKind::Video:
    default:
      return RS_MEDIA_VIDEO;
  }
}

rs_packet* make_handle(PacketPtr ptr) {
  auto* handle = new (std::nothrow) rs_packet();
  if (handle == nullptr) {
    return nullptr;
  }
  handle->ptr = std::move(ptr);
  return handle;
}

void release_handle(rs_packet* packet) {
  if (packet != nullptr && packet->refs.fetch_sub(1) == 1) {
    delete packet;
  }
}

// Adapts a C callback bundle to the C++ sink interface.
class CSink final : public resaitrea::IPacketSink {
 public:
  explicit CSink(rs_sink_callbacks callbacks) : callbacks_(callbacks) {}

  ~CSink() override {
    if (callbacks_.destroy != nullptr) {
      callbacks_.destroy(callbacks_.user_data);
    }
  }

  bool on_packet(const PacketPtr& packet) override {
    if (callbacks_.deliver == nullptr) {
      return false;
    }

    if (t_publishing != nullptr && t_publishing->ptr.get() == packet.get()) {
      return callbacks_.deliver(callbacks_.user_data, t_publishing) == 0;
    }

    // Publishing through the C++ API directly: hand out a transient handle.
    rs_packet* handle = make_handle(packet);
    if (handle == nullptr) {
      return false;
    }
    const int rc = callbacks_.deliver(callbacks_.user_data, handle);
    release_handle(handle);
    return rc == 0;
  }

  [[nodiscard]] std::size_t queue_depth() const noexcept override {
    if (callbacks_.queue_depth == nullptr) {
      return 0;
    }
    return callbacks_.queue_depth(callbacks_.user_data);
  }

  [[nodiscard]] std::string_view name() const noexcept override {
    return "c-sink";
  }

 private:
  const rs_sink_callbacks callbacks_;
};


AdaptiveScheduler::Config to_config(const rs_hub_config* config) {
  AdaptiveScheduler::Config out;
  if (config == nullptr) {
    return out;
  }
  out.high_watermark = config->high_watermark;
  out.critical_watermark = config->critical_watermark;
  out.low_watermark = config->low_watermark;
  out.drop_b_frames = config->drop_b_frames != 0;
  out.drop_non_key_when_critical = config->drop_non_key_when_critical != 0;
  return out;
}

}  // namespace

// The opaque rs_sink handle. It holds a weak reference so the adapter (and its
// destroy callback) is released as soon as the hub detaches it, while the handle
// itself stays safe to pass around until rs_hub_destroy().
struct rs_sink {
  std::weak_ptr<CSink> sink;
  rs_sink_role role = RS_SINK_SECONDARY;
#if RS_HAS_WS
  // Set for sinks created by rs_hub_add_websocket_sink().
  std::shared_ptr<resaitrea::WebSocketSink> websocket;
#endif
};

struct rs_hub {
  explicit rs_hub(AdaptiveScheduler::Config config)
      : hub(std::make_unique<PacketHub>(config)) {}

  void set_last_error(std::string message) {
    std::lock_guard<std::mutex> lock(mutex);
    last_error = std::move(message);
  }

  std::unique_ptr<PacketHub> hub;
  mutable std::mutex mutex;
  std::vector<std::unique_ptr<rs_sink>> handles;
  std::string last_error;
};

extern "C" {

const char* rs_version(void) { return "0.1.0"; }

const char* rs_status_string(rs_status status) {
  switch (status) {
    case RS_OK:
      return "ok";
    case RS_ERR_INVALID_ARGUMENT:
      return "invalid argument";
    case RS_ERR_OUT_OF_MEMORY:
      return "out of memory";
    case RS_ERR_SINK_EXISTS:
      return "sink already attached";
    case RS_ERR_PRIMARY_EXISTS:
      return "primary sink already attached";
    case RS_ERR_SINK_NOT_FOUND:
      return "sink not found";
    case RS_ERR_UNSUPPORTED:
      return "unsupported";
    case RS_ERR_TRANSPORT:
      return "transport error";
  }
  return "unknown status";
}

/* ----------------------------- packets ------------------------------ */

rs_packet* rs_packet_create(const uint8_t* data, size_t size,
                            int32_t stream_index, int64_t pts, int64_t dts,
                            uint32_t flags, rs_media_kind kind) {
  if (data == nullptr && size > 0) {
    return nullptr;
  }
  std::vector<std::uint8_t> bytes;
  if (size > 0) {
    bytes.assign(data, data + size);
  }
  const PayloadBuffer payload = resaitrea::make_payload(std::move(bytes));
  auto packet = EncodedPacket::create(stream_index, pts, dts,
                                      static_cast<resaitrea::PacketFlags>(flags),
                                      payload, to_media_kind(kind));
  return make_handle(std::move(packet));
}

rs_packet* rs_packet_create_borrowed(const uint8_t* data, size_t size,
                                     int32_t stream_index, int64_t pts,
                                     int64_t dts, uint32_t flags,
                                     rs_media_kind kind,
                                     rs_payload_release_fn release_fn,
                                     void* release_cookie) {
  if (data == nullptr && size > 0) {
    return nullptr;
  }
  std::function<void()> releaser;
  if (release_fn != nullptr) {
    releaser = [release_fn, release_cookie]() { release_fn(release_cookie); };
  }
  const PayloadBuffer payload =
      resaitrea::make_borrowed_payload(data, size, std::move(releaser));
  auto packet = EncodedPacket::create(stream_index, pts, dts,
                                      static_cast<resaitrea::PacketFlags>(flags),
                                      payload, to_media_kind(kind));
  return make_handle(std::move(packet));
}

rs_packet* rs_packet_retain(rs_packet* packet) {
  if (packet != nullptr) {
    packet->refs.fetch_add(1);
  }
  return packet;
}

void rs_packet_release(rs_packet* packet) { release_handle(packet); }

const uint8_t* rs_packet_data(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? packet->ptr->data() : nullptr;
}

size_t rs_packet_size(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? packet->ptr->size() : 0;
}

int32_t rs_packet_stream_index(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? packet->ptr->stream_index() : 0;
}

int64_t rs_packet_pts(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? packet->ptr->pts() : 0;
}

int64_t rs_packet_dts(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? packet->ptr->dts() : 0;
}

uint32_t rs_packet_flags(const rs_packet* packet) {
  return packet != nullptr && packet->ptr
             ? static_cast<uint32_t>(packet->ptr->flags())
             : 0u;
}

int rs_packet_is_keyframe(const rs_packet* packet) {
  return packet != nullptr && packet->ptr && packet->ptr->is_keyframe() ? 1 : 0;
}

int rs_packet_is_bframe(const rs_packet* packet) {
  return packet != nullptr && packet->ptr && packet->ptr->is_b_frame() ? 1 : 0;
}

rs_media_kind rs_packet_media_kind(const rs_packet* packet) {
  return packet != nullptr && packet->ptr ? from_media_kind(packet->ptr->media_kind())
                                          : RS_MEDIA_VIDEO;
}

int rs_packet_refcount(const rs_packet* packet) {
  return packet != nullptr ? packet->refs.load() : 0;
}

/* ------------------------------- hub -------------------------------- */

rs_status rs_hub_default_config(rs_hub_config* out) {
  if (out == nullptr) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const AdaptiveScheduler::Config defaults{};
  std::memset(out, 0, sizeof(*out));
  out->struct_size = sizeof(rs_hub_config);
  out->high_watermark = defaults.high_watermark;
  out->critical_watermark = defaults.critical_watermark;
  out->low_watermark = defaults.low_watermark;
  out->drop_b_frames = defaults.drop_b_frames ? 1 : 0;
  out->drop_non_key_when_critical = defaults.drop_non_key_when_critical ? 1 : 0;
  return RS_OK;
}

rs_hub* rs_hub_create(const rs_hub_config* config) {
  if (config != nullptr && config->struct_size != sizeof(rs_hub_config)) {
    return nullptr;
  }
  auto* hub = new (std::nothrow) rs_hub(to_config(config));
  return hub;
}

void rs_hub_destroy(rs_hub* hub) {
  if (hub == nullptr) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(hub->mutex);
    for (auto& handle : hub->handles) {
      if (auto sink = handle->sink.lock()) {
        hub->hub->remove_sink(sink.get());
      }
    }
    hub->handles.clear();
  }
  delete hub;
}

rs_status rs_hub_get_stats(const rs_hub* hub, rs_hub_stats* out) {
  if (hub == nullptr || out == nullptr ||
      out->struct_size != sizeof(rs_hub_stats)) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const PacketHub::Stats stats = hub->hub->stats();
  out->packets_published = stats.published;
  out->packets_forwarded = stats.forwarded;
  out->packets_dropped = stats.dropped;
  out->packets_refused = stats.refused;
  out->sink_count = stats.sinks.size();
  return RS_OK;
}

rs_status rs_hub_get_sink_stats(const rs_hub* hub, const rs_sink* sink,
                                rs_sink_stats* out) {
  if (hub == nullptr || sink == nullptr || out == nullptr ||
      out->struct_size != sizeof(rs_sink_stats)) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const auto adapter = sink->sink.lock();
#if RS_HAS_WS
  if (!adapter && sink->websocket) {
    // Built-in transport: the hub counts the same way for any IPacketSink.
    PacketHub::SinkStats stats;
    if (!hub->hub->sink_stats(sink->websocket.get(), stats)) {
      return RS_ERR_SINK_NOT_FOUND;
    }
    out->role = stats.role == PacketHub::SinkRole::Primary ? RS_SINK_PRIMARY
                                                          : RS_SINK_SECONDARY;
    out->delivered = stats.delivered;
    out->dropped = stats.dropped;
    out->refused = stats.refused;
    out->queue_depth = stats.queue_depth;
    out->congested = stats.congested ? 1 : 0;
    return RS_OK;
  }
#endif
  if (!adapter) {
    return RS_ERR_SINK_NOT_FOUND;
  }
  PacketHub::SinkStats stats;
  if (!hub->hub->sink_stats(adapter.get(), stats)) {
    return RS_ERR_SINK_NOT_FOUND;
  }
  out->role = stats.role == PacketHub::SinkRole::Primary ? RS_SINK_PRIMARY
                                                        : RS_SINK_SECONDARY;
  out->delivered = stats.delivered;
  out->dropped = stats.dropped;
  out->refused = stats.refused;
  out->queue_depth = stats.queue_depth;
  out->congested = stats.congested ? 1 : 0;
  return RS_OK;
}

rs_status rs_hub_set_sink_role(rs_hub* hub, rs_sink* sink, rs_sink_role role) {
  if (hub == nullptr || sink == nullptr) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const auto adapter = sink->sink.lock();
  if (!adapter) {
    return RS_ERR_SINK_NOT_FOUND;
  }
  const PacketHub::SinkRole cpp_role =
      role == RS_SINK_PRIMARY ? PacketHub::SinkRole::Primary
                              : PacketHub::SinkRole::Secondary;
  if (!hub->hub->set_sink_role(adapter.get(), cpp_role)) {
    return hub->hub->has_primary() ? RS_ERR_PRIMARY_EXISTS
                                   : RS_ERR_SINK_NOT_FOUND;
  }
  return RS_OK;
}

size_t rs_hub_sink_count(const rs_hub* hub) {
  return hub != nullptr ? hub->hub->sink_count() : 0;
}

/* ------------------------------ sinks ------------------------------- */

rs_status rs_hub_add_sink(rs_hub* hub, const rs_sink_callbacks* callbacks,
                          rs_sink_role role, rs_sink** out_sink) {
  if (hub == nullptr || callbacks == nullptr || callbacks->deliver == nullptr ||
      callbacks->struct_size != sizeof(rs_sink_callbacks)) {
    return RS_ERR_INVALID_ARGUMENT;
  }

  auto adapter = std::make_shared<CSink>(*callbacks);
  const PacketHub::SinkRole cpp_role =
      role == RS_SINK_PRIMARY ? PacketHub::SinkRole::Primary
                              : PacketHub::SinkRole::Secondary;

  if (!hub->hub->add_sink(adapter, cpp_role)) {
    return cpp_role == PacketHub::SinkRole::Primary && hub->hub->has_primary()
               ? RS_ERR_PRIMARY_EXISTS
               : RS_ERR_SINK_EXISTS;
  }

  std::lock_guard<std::mutex> lock(hub->mutex);
  auto handle = std::make_unique<rs_sink>();
  handle->sink = adapter;
  handle->role = role;
  rs_sink* raw = handle.get();
  hub->handles.push_back(std::move(handle));

  if (out_sink != nullptr) {
    *out_sink = raw;
  }
  return RS_OK;
}

rs_status rs_hub_remove_sink(rs_hub* hub, rs_sink* sink) {
  if (hub == nullptr || sink == nullptr) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const auto adapter = sink->sink.lock();
  if (adapter) {
    if (!hub->hub->remove_sink(adapter.get())) {
      return RS_ERR_SINK_NOT_FOUND;
    }
    return RS_OK;
  }
#if RS_HAS_WS
  const std::shared_ptr<resaitrea::WebSocketSink> websocket = sink->websocket;
  if (!websocket || !hub->hub->remove_sink(websocket.get())) {
    return RS_ERR_SINK_NOT_FOUND;
  }
  websocket->stop();
  return RS_OK;
#else
  return RS_ERR_SINK_NOT_FOUND;
#endif
}

rs_status rs_hub_publish(rs_hub* hub, const rs_packet* packet) {
  if (hub == nullptr || packet == nullptr) {
    return RS_ERR_INVALID_ARGUMENT;
  }

  // Guard against re-entrant publishing from a sink callback.
  const rs_packet* previous = t_publishing;
  t_publishing = packet;
  hub->hub->publish(packet->ptr);
  t_publishing = previous;
  return RS_OK;
}

const char* rs_hub_last_error(const rs_hub* hub) {
  if (hub == nullptr) {
    return "";
  }
  std::lock_guard<std::mutex> lock(hub->mutex);
  return hub->last_error.c_str();
}

/* --------------------------- websocket sink ------------------------- */

int rs_websocket_tls_supported(void) {
#if RS_HAS_WS && defined(IXWEBSOCKET_USE_TLS)
  return 1;
#else
  return 0;
#endif
}

rs_status rs_hub_add_websocket_sink(rs_hub* hub, const rs_ws_sink_config* config,
                                    rs_sink_role role, rs_sink** out_sink) {
  if (hub == nullptr || config == nullptr ||
      config->struct_size != sizeof(rs_ws_sink_config) || config->url == nullptr ||
      config->url[0] == '\0') {
    return RS_ERR_INVALID_ARGUMENT;
  }
#if !RS_HAS_WS
  hub->set_last_error("library built without the WebSocket transport");
  return RS_ERR_UNSUPPORTED;
#else
  resaitrea::WebSocketSinkConfig sink_config;
  sink_config.url = config->url;
  if (config->token != nullptr) {
    sink_config.token = config->token;
  }
  if (config->max_queue > 0) {
    sink_config.max_queue = config->max_queue;
  }
  if (config->tls_ca_file != nullptr) {
    sink_config.tls_ca_file = config->tls_ca_file;
  }
  if (config->tls_client_cert_file != nullptr) {
    sink_config.tls_client_cert_file = config->tls_client_cert_file;
  }
  if (config->tls_client_key_file != nullptr) {
    sink_config.tls_client_key_file = config->tls_client_key_file;
  }
  sink_config.tls_insecure_skip_verify = config->tls_insecure_skip_verify != 0;

  auto websocket = std::make_shared<resaitrea::WebSocketSink>(sink_config);
  std::string error;
  if (!websocket->start(&error)) {
    hub->set_last_error(error.empty() ? "cannot start the WebSocket sink" : error);
    return RS_ERR_TRANSPORT;
  }

  const PacketHub::SinkRole cpp_role =
      role == RS_SINK_PRIMARY ? PacketHub::SinkRole::Primary
                              : PacketHub::SinkRole::Secondary;
  if (!hub->hub->add_sink(websocket, cpp_role)) {
    websocket->stop();
    const bool primary_taken =
        cpp_role == PacketHub::SinkRole::Primary && hub->hub->has_primary();
    hub->set_last_error(primary_taken ? "a primary sink is already attached"
                                      : "the sink is already attached");
    return primary_taken ? RS_ERR_PRIMARY_EXISTS : RS_ERR_SINK_EXISTS;
  }

  hub->set_last_error({});

  std::lock_guard<std::mutex> lock(hub->mutex);
  auto handle = std::make_unique<rs_sink>();
  handle->sink = std::weak_ptr<CSink>();
  handle->role = role;
  handle->websocket = std::move(websocket);
  rs_sink* raw = handle.get();
  hub->handles.push_back(std::move(handle));
  if (out_sink != nullptr) {
    *out_sink = raw;
  }
  return RS_OK;
#endif
}

rs_status rs_hub_get_ws_stats(const rs_hub* hub, const rs_sink* sink,
                              rs_ws_stats* out) {
  if (hub == nullptr || sink == nullptr || out == nullptr ||
      out->struct_size != sizeof(rs_ws_stats)) {
    return RS_ERR_INVALID_ARGUMENT;
  }
#if !RS_HAS_WS
  return RS_ERR_UNSUPPORTED;
#else
  const std::shared_ptr<resaitrea::WebSocketSink> websocket = sink->websocket;
  if (!websocket) {
    return RS_ERR_UNSUPPORTED;
  }
  const auto stats = websocket->stats();
  out->connected = websocket->is_connected() ? 1 : 0;
  out->enqueued = stats.enqueued;
  out->sent = stats.sent;
  out->failed = stats.failed;
  out->queue_depth = stats.queue_depth;
  out->peak_queue_depth = stats.peak_queue_depth;
  return RS_OK;
#endif
}

}  // extern "C"
