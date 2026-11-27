// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/c_api.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <mutex>
#include <vector>

namespace {

// Plain-C-style sink used the way the JNI layer and the OBS plugin will use it.
struct RecordingSink {
  RecordingSink() = default;
  RecordingSink(const RecordingSink&) = delete;
  RecordingSink& operator=(const RecordingSink&) = delete;

  // The callback only guarantees the handle for the duration of the call, so a
  // sink that keeps it must retain it (this is the contract JNI/OBS follow).
  ~RecordingSink() {
    for (const auto* handle : handles) {
      rs_packet_release(const_cast<rs_packet*>(handle));
    }
  }

  std::mutex mutex;
  std::vector<const rs_packet*> handles;
  std::vector<const uint8_t*> data;
  std::vector<std::vector<uint8_t>> copies;
  std::size_t depth = 0;
  std::size_t depth_per_packet = 0;
  int delivers = 0;
  int destroys = 0;
  bool accept = true;

  std::size_t count() {
    std::lock_guard<std::mutex> lock(mutex);
    return handles.size();
  }

  std::size_t count_keyframes() {
    std::lock_guard<std::mutex> lock(mutex);
    std::size_t total = 0;
    for (const auto* handle : handles) {
      if (rs_packet_is_keyframe(handle) != 0) {
        ++total;
      }
    }
    return total;
  }

  std::size_t count_b_frames() {
    std::lock_guard<std::mutex> lock(mutex);
    std::size_t total = 0;
    for (const auto* handle : handles) {
      if (rs_packet_is_bframe(handle) != 0) {
        ++total;
      }
    }
    return total;
  }
};

int deliver_callback(void* user_data, const rs_packet* packet) {
  auto* sink = static_cast<RecordingSink*>(user_data);
  std::lock_guard<std::mutex> lock(sink->mutex);
  ++sink->delivers;
  if (!sink->accept) {
    return 1;
  }
  sink->handles.push_back(rs_packet_retain(const_cast<rs_packet*>(packet)));
  sink->data.push_back(rs_packet_data(packet));
  const uint8_t* bytes = rs_packet_data(packet);
  sink->copies.emplace_back(bytes, bytes + rs_packet_size(packet));
  sink->depth += sink->depth_per_packet;
  return 0;
}

size_t depth_callback(void* user_data) {
  auto* sink = static_cast<RecordingSink*>(user_data);
  return sink->depth;
}

void destroy_callback(void* user_data) {
  auto* sink = static_cast<RecordingSink*>(user_data);
  ++sink->destroys;
}

rs_sink_callbacks make_callbacks(RecordingSink& sink, bool with_depth = false) {
  rs_sink_callbacks callbacks{};
  callbacks.struct_size = sizeof(rs_sink_callbacks);
  callbacks.deliver = &deliver_callback;
  callbacks.queue_depth = with_depth ? &depth_callback : nullptr;
  callbacks.destroy = &destroy_callback;
  callbacks.user_data = &sink;
  return callbacks;
}

rs_hub_config make_config(std::size_t high, std::size_t critical,
                          std::size_t low) {
  rs_hub_config config{};
  config.struct_size = sizeof(rs_hub_config);
  config.high_watermark = high;
  config.critical_watermark = critical;
  config.low_watermark = low;
  config.drop_b_frames = 1;
  config.drop_non_key_when_critical = 1;
  return config;
}

rs_packet* make_packet(std::int64_t pts, uint32_t flags,
                       std::vector<uint8_t> bytes = {1, 2, 3}) {
  return rs_packet_create(bytes.data(), bytes.size(), 0, pts, pts - 1, flags,
                          RS_MEDIA_VIDEO);
}

}  // namespace

TEST(CApi, ReportsVersionAndStatusStrings) {
  EXPECT_NE(rs_version(), nullptr);
  EXPECT_STRNE(rs_version(), "");
  for (rs_status status :
       {RS_OK, RS_ERR_INVALID_ARGUMENT, RS_ERR_OUT_OF_MEMORY, RS_ERR_SINK_EXISTS,
        RS_ERR_PRIMARY_EXISTS, RS_ERR_SINK_NOT_FOUND, RS_ERR_UNSUPPORTED}) {
    EXPECT_NE(rs_status_string(status), nullptr);
  }
}

TEST(CApi, PacketExposesItsMetadata) {
  const std::vector<uint8_t> bytes{9, 8, 7, 6};
  rs_packet* packet = rs_packet_create(bytes.data(), bytes.size(), 2, 1000, 900,
                                       RS_PACKET_FLAG_KEYFRAME,
                                       RS_MEDIA_VIDEO);
  ASSERT_NE(packet, nullptr);

  EXPECT_EQ(rs_packet_stream_index(packet), 2);
  EXPECT_EQ(rs_packet_pts(packet), 1000);
  EXPECT_EQ(rs_packet_dts(packet), 900);
  EXPECT_EQ(rs_packet_size(packet), bytes.size());
  EXPECT_EQ(rs_packet_flags(packet), static_cast<uint32_t>(RS_PACKET_FLAG_KEYFRAME));
  EXPECT_EQ(rs_packet_is_keyframe(packet), 1);
  EXPECT_EQ(rs_packet_is_bframe(packet), 0);
  EXPECT_EQ(rs_packet_media_kind(packet), RS_MEDIA_VIDEO);
  ASSERT_NE(rs_packet_data(packet), nullptr);
  EXPECT_EQ(rs_packet_data(packet)[0], 9);

  rs_packet_release(packet);
}

TEST(CApi, PacketCreateValidatesArguments) {
  EXPECT_EQ(rs_packet_create(nullptr, 4, 0, 0, 0, 0, RS_MEDIA_VIDEO), nullptr);
  // Zero-size packets are legal.
  rs_packet* empty = rs_packet_create(nullptr, 0, 0, 0, 0, 0, RS_MEDIA_AUDIO);
  ASSERT_NE(empty, nullptr);
  EXPECT_EQ(rs_packet_size(empty), 0u);
  EXPECT_EQ(rs_packet_media_kind(empty), RS_MEDIA_AUDIO);
  rs_packet_release(empty);
}

TEST(CApi, PacketIsReferenceCounted) {
  rs_packet* packet = make_packet(10, RS_PACKET_FLAG_NONE);
  ASSERT_NE(packet, nullptr);
  EXPECT_EQ(rs_packet_refcount(packet), 1);

  EXPECT_EQ(rs_packet_retain(packet), packet);
  EXPECT_EQ(rs_packet_refcount(packet), 2);

  rs_packet_release(packet);
  EXPECT_EQ(rs_packet_refcount(packet), 1);
  rs_packet_release(packet);

  // Null-safety on the accessor surface.
  EXPECT_EQ(rs_packet_data(nullptr), nullptr);
  EXPECT_EQ(rs_packet_size(nullptr), 0u);
  EXPECT_EQ(rs_packet_is_keyframe(nullptr), 0);
  rs_packet_release(nullptr);
}

TEST(CApi, BorrowedPayloadIsNotCopiedAndReleasedOnce) {
  std::vector<uint8_t> buffer{4, 5, 6};
  int releases = 0;

  rs_packet* packet = rs_packet_create_borrowed(
      buffer.data(), buffer.size(), 0, 0, 0, RS_PACKET_FLAG_BFRAME,
      RS_MEDIA_VIDEO,
      [](void* cookie) { ++*static_cast<int*>(cookie); }, &releases);
  ASSERT_NE(packet, nullptr);

  EXPECT_EQ(rs_packet_data(packet), buffer.data());
  EXPECT_EQ(rs_packet_is_bframe(packet), 1);
  EXPECT_EQ(releases, 0);

  rs_packet_release(packet);
  EXPECT_EQ(releases, 1);
}

TEST(CApi, HubFansOutTheSameHandleToEverySink) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  RecordingSink primary;
  RecordingSink secondary;
  rs_sink_callbacks primary_callbacks = make_callbacks(primary);
  rs_sink_callbacks secondary_callbacks = make_callbacks(secondary);
  rs_sink* primary_handle = nullptr;

  ASSERT_EQ(rs_hub_add_sink(hub, &primary_callbacks, RS_SINK_PRIMARY,
                            &primary_handle),
            RS_OK);
  ASSERT_EQ(rs_hub_add_sink(hub, &secondary_callbacks, RS_SINK_SECONDARY,
                            nullptr),
            RS_OK);
  ASSERT_NE(primary_handle, nullptr);
  EXPECT_EQ(rs_hub_sink_count(hub), 2u);

  for (std::int64_t i = 0; i < 5; ++i) {
    rs_packet* packet = make_packet(i, i == 0 ? RS_PACKET_FLAG_KEYFRAME
                                              : RS_PACKET_FLAG_NONE);
    ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
    // Only the two sinks hold an extra reference: the hub borrows the packet.
    EXPECT_EQ(rs_packet_refcount(packet), 3);
    rs_packet_release(packet);
  }

  ASSERT_EQ(primary.count(), 5u);
  ASSERT_EQ(secondary.count(), 5u);

  // Same rs_packet* handle on both sinks: no per-sink copy of the packet. The
  // handles outlive the publisher's own reference, so the payload is shared.
  for (std::size_t i = 0; i < 5; ++i) {
    EXPECT_EQ(primary.handles[i], secondary.handles[i]);
    EXPECT_EQ(primary.data[i], secondary.data[i]);
    EXPECT_EQ(primary.copies[i], secondary.copies[i]);
    EXPECT_EQ(rs_packet_pts(primary.handles[i]), static_cast<std::int64_t>(i));
  }

  rs_hub_stats stats{};
  stats.struct_size = sizeof(rs_hub_stats);
  ASSERT_EQ(rs_hub_get_stats(hub, &stats), RS_OK);
  EXPECT_EQ(stats.packets_published, 5u);
  EXPECT_EQ(stats.packets_forwarded, 10u);
  EXPECT_EQ(stats.packets_dropped, 0u);
  EXPECT_EQ(stats.sink_count, 2u);

  rs_hub_destroy(hub);
  EXPECT_EQ(primary.destroys, 1);
  EXPECT_EQ(secondary.destroys, 1);
}

TEST(CApi, SlowSecondaryShedsBFramesWhilePrimaryGetsEverything) {
  // Congestion starts at depth 1, i.e. from the first B-frame onwards.
  rs_hub_config config = make_config(/*high=*/1, /*critical=*/1000, /*low=*/0);
  rs_hub* hub = rs_hub_create(&config);
  ASSERT_NE(hub, nullptr);

  RecordingSink primary;
  RecordingSink secondary;
  secondary.depth_per_packet = 1;  // never drains -> backpressure

  rs_sink_callbacks primary_callbacks = make_callbacks(primary);
  rs_sink_callbacks secondary_callbacks = make_callbacks(secondary, true);

  ASSERT_EQ(rs_hub_add_sink(hub, &primary_callbacks, RS_SINK_PRIMARY, nullptr),
            RS_OK);
  rs_sink* secondary_handle = nullptr;
  ASSERT_EQ(rs_hub_add_sink(hub, &secondary_callbacks, RS_SINK_SECONDARY,
                            &secondary_handle),
            RS_OK);

  std::size_t keyframes = 0;
  std::size_t b_frames = 0;
  constexpr std::size_t kPackets = 30;
  for (std::size_t i = 0; i < kPackets; ++i) {
    uint32_t flags = RS_PACKET_FLAG_NONE;
    if (i == 0) {
      flags = RS_PACKET_FLAG_KEYFRAME;
      ++keyframes;
    } else if (i % 3 != 0) {
      flags = RS_PACKET_FLAG_BFRAME;
      ++b_frames;
    }
    rs_packet* packet = make_packet(static_cast<std::int64_t>(i), flags);
    ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
    rs_packet_release(packet);
  }

  // Primary: 100% of the packets.
  EXPECT_EQ(primary.count(), kPackets);
  EXPECT_EQ(primary.count_b_frames(), b_frames);

  // Secondary: keyframes survive, B-frames were shed.
  EXPECT_EQ(secondary.count_keyframes(), keyframes);
  EXPECT_EQ(secondary.count_b_frames(), 0u);
  EXPECT_EQ(secondary.count(), kPackets - b_frames);

  rs_sink_stats sink_stats{};
  sink_stats.struct_size = sizeof(rs_sink_stats);
  ASSERT_EQ(rs_hub_get_sink_stats(hub, secondary_handle, &sink_stats), RS_OK);
  EXPECT_EQ(sink_stats.role, RS_SINK_SECONDARY);
  EXPECT_EQ(sink_stats.delivered, kPackets - b_frames);
  EXPECT_EQ(sink_stats.dropped, b_frames);
  EXPECT_EQ(sink_stats.congested, 1);

  rs_hub_stats stats{};
  stats.struct_size = sizeof(rs_hub_stats);
  ASSERT_EQ(rs_hub_get_stats(hub, &stats), RS_OK);
  EXPECT_EQ(stats.packets_published, kPackets);
  EXPECT_EQ(stats.packets_dropped, b_frames);

  rs_hub_destroy(hub);
}

TEST(CApi, SinkRoleCanBeChanged) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  RecordingSink first;
  RecordingSink second;
  rs_sink_callbacks first_callbacks = make_callbacks(first);
  rs_sink_callbacks second_callbacks = make_callbacks(second);
  rs_sink* first_handle = nullptr;
  rs_sink* second_handle = nullptr;

  ASSERT_EQ(rs_hub_add_sink(hub, &first_callbacks, RS_SINK_PRIMARY,
                            &first_handle),
            RS_OK);
  ASSERT_EQ(rs_hub_add_sink(hub, &second_callbacks, RS_SINK_SECONDARY,
                            &second_handle),
            RS_OK);

  // A second primary is refused.
  EXPECT_EQ(rs_hub_set_sink_role(hub, second_handle, RS_SINK_PRIMARY),
            RS_ERR_PRIMARY_EXISTS);

  ASSERT_EQ(rs_hub_set_sink_role(hub, first_handle, RS_SINK_SECONDARY), RS_OK);
  ASSERT_EQ(rs_hub_set_sink_role(hub, second_handle, RS_SINK_PRIMARY), RS_OK);

  rs_sink_stats stats{};
  stats.struct_size = sizeof(rs_sink_stats);
  ASSERT_EQ(rs_hub_get_sink_stats(hub, second_handle, &stats), RS_OK);
  EXPECT_EQ(stats.role, RS_SINK_PRIMARY);

  rs_hub_destroy(hub);
}

TEST(CApi, RejectsInvalidArguments) {
  rs_hub* defaults = rs_hub_create(nullptr);  // NULL config means defaults
  ASSERT_NE(defaults, nullptr);
  rs_hub_destroy(defaults);

  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  RecordingSink sink;
  rs_sink_callbacks callbacks = make_callbacks(sink);
  rs_packet* packet = make_packet(0, RS_PACKET_FLAG_NONE);

  EXPECT_EQ(rs_hub_publish(nullptr, packet), RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_publish(hub, nullptr), RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_add_sink(nullptr, &callbacks, RS_SINK_SECONDARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_add_sink(hub, nullptr, RS_SINK_SECONDARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);

  rs_sink_callbacks no_deliver = callbacks;
  no_deliver.deliver = nullptr;
  EXPECT_EQ(rs_hub_add_sink(hub, &no_deliver, RS_SINK_SECONDARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);

  rs_sink_callbacks wrong_size = callbacks;
  wrong_size.struct_size = 0;
  EXPECT_EQ(rs_hub_add_sink(hub, &wrong_size, RS_SINK_SECONDARY, nullptr),
            RS_ERR_INVALID_ARGUMENT);

  rs_hub_stats stats{};
  stats.struct_size = 0;
  EXPECT_EQ(rs_hub_get_stats(hub, &stats), RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_get_stats(nullptr, &stats), RS_ERR_INVALID_ARGUMENT);

  EXPECT_EQ(rs_hub_remove_sink(hub, nullptr), RS_ERR_INVALID_ARGUMENT);
  EXPECT_EQ(rs_hub_set_sink_role(hub, nullptr, RS_SINK_PRIMARY),
            RS_ERR_INVALID_ARGUMENT);

  // A hub config with a bogus struct_size is refused.
  rs_hub_config bad_config{};
  bad_config.struct_size = 1;
  EXPECT_EQ(rs_hub_create(&bad_config), nullptr);

  rs_packet_release(packet);
  rs_hub_destroy(hub);
}

TEST(CApi, DefaultConfigMatchesTheSchedulerDefaults) {
  rs_hub_config config{};
  ASSERT_EQ(rs_hub_default_config(&config), RS_OK);
  EXPECT_EQ(config.struct_size, sizeof(rs_hub_config));
  EXPECT_GT(config.high_watermark, 0u);
  EXPECT_GE(config.critical_watermark, config.high_watermark);
  EXPECT_LE(config.low_watermark, config.high_watermark);
  EXPECT_EQ(config.drop_b_frames, 1);
  EXPECT_EQ(rs_hub_default_config(nullptr), RS_ERR_INVALID_ARGUMENT);
}

TEST(CApi, RemovedSinkStopsReceivingAndIsDestroyed) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  RecordingSink sink;
  rs_sink_callbacks callbacks = make_callbacks(sink);
  rs_sink* handle = nullptr;
  ASSERT_EQ(rs_hub_add_sink(hub, &callbacks, RS_SINK_SECONDARY, &handle), RS_OK);

  rs_packet* packet = make_packet(0, RS_PACKET_FLAG_KEYFRAME);
  ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
  ASSERT_EQ(sink.count(), 1u);

  ASSERT_EQ(rs_hub_remove_sink(hub, handle), RS_OK);
  EXPECT_EQ(sink.destroys, 1);
  EXPECT_EQ(rs_hub_sink_count(hub), 0u);

  ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
  EXPECT_EQ(sink.count(), 1u);

  // The detached handle is reported as gone, not as a crash.
  rs_sink_stats stats{};
  stats.struct_size = sizeof(rs_sink_stats);
  EXPECT_EQ(rs_hub_get_sink_stats(hub, handle, &stats), RS_ERR_SINK_NOT_FOUND);
  EXPECT_EQ(rs_hub_remove_sink(hub, handle), RS_ERR_SINK_NOT_FOUND);

  rs_packet_release(packet);
  rs_hub_destroy(hub);
}

TEST(CApi, RefusingSinkIsReportedInStats) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  RecordingSink refusing;
  refusing.accept = false;
  RecordingSink accepting;
  rs_sink_callbacks refusing_callbacks = make_callbacks(refusing);
  rs_sink_callbacks accepting_callbacks = make_callbacks(accepting);

  ASSERT_EQ(rs_hub_add_sink(hub, &refusing_callbacks, RS_SINK_SECONDARY,
                            nullptr),
            RS_OK);
  ASSERT_EQ(rs_hub_add_sink(hub, &accepting_callbacks, RS_SINK_SECONDARY,
                            nullptr),
            RS_OK);

  rs_packet* packet = make_packet(0, RS_PACKET_FLAG_NONE);
  ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);

  rs_hub_stats stats{};
  stats.struct_size = sizeof(rs_hub_stats);
  ASSERT_EQ(rs_hub_get_stats(hub, &stats), RS_OK);
  EXPECT_EQ(stats.packets_refused, 1u);
  EXPECT_EQ(stats.packets_forwarded, 1u);
  EXPECT_EQ(accepting.count(), 1u);

  rs_packet_release(packet);
  rs_hub_destroy(hub);
}

TEST(CApi, SinkCanRetainThePacketDuringDelivery) {
  rs_hub* hub = rs_hub_create(nullptr);
  ASSERT_NE(hub, nullptr);

  static rs_packet* retained = nullptr;
  struct RetainingSink {
    static int deliver(void*, const rs_packet* packet) {
      retained = rs_packet_retain(const_cast<rs_packet*>(packet));
      return 0;
    }
  };

  rs_sink_callbacks callbacks{};
  callbacks.struct_size = sizeof(rs_sink_callbacks);
  callbacks.deliver = &RetainingSink::deliver;
  ASSERT_EQ(rs_hub_add_sink(hub, &callbacks, RS_SINK_SECONDARY, nullptr), RS_OK);

  rs_packet* packet = make_packet(0, RS_PACKET_FLAG_KEYFRAME);
  ASSERT_EQ(rs_hub_publish(hub, packet), RS_OK);
  ASSERT_EQ(retained, packet);
  EXPECT_EQ(rs_packet_refcount(packet), 2);

  rs_packet_release(packet);
  ASSERT_NE(retained, nullptr);
  EXPECT_EQ(rs_packet_refcount(retained), 1);
  EXPECT_EQ(rs_packet_is_keyframe(retained), 1);
  rs_packet_release(retained);
  retained = nullptr;

  rs_hub_destroy(hub);
}
