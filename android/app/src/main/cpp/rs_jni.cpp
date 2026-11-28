// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.
//
// JNI bridge between MediaCodec output and libresaitrea's PacketHub.
//
// Zero copy: an output ByteBuffer is handed to rs_packet_create_borrowed(), so
// the EncodedPacket points straight at the codec's memory. The codec buffer is
// only returned to MediaCodec when the last reference to the packet is gone,
// which is exactly what rs_payload_release_fn exists for. No frame is ever
// memcpy'd on its way to the tunnel.

#include <jni.h>

#include <android/log.h>

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "resaitrea/c_api.h"

#define RS_LOG_TAG "ReSaitreaJNI"
#define RS_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, RS_LOG_TAG, __VA_ARGS__)

namespace {

// Pending release for one borrowed buffer; freed by release_payload().
struct BorrowedPayload {
  JavaVM* vm = nullptr;
  jobject releaser = nullptr;
  jmethodID release = nullptr;
};

// Attaches the current thread for the duration of a JNI callback. Sink workers
// are not JVM threads, so they must be attached before touching objects.
class EnvScope {
 public:
  explicit EnvScope(JavaVM* vm) : vm_(vm) {
    if (vm_ == nullptr) {
      return;
    }
    if (vm_->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6) != JNI_OK) {
      if (vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK) {
        attached_ = true;
      } else {
        env_ = nullptr;
      }
    }
  }

  ~EnvScope() {
    if (attached_ && vm_ != nullptr) {
      vm_->DetachCurrentThread();
    }
  }

  EnvScope(const EnvScope&) = delete;
  EnvScope& operator=(const EnvScope&) = delete;

  JNIEnv* env() const { return env_; }

 private:
  JavaVM* vm_ = nullptr;
  JNIEnv* env_ = nullptr;
  bool attached_ = false;
};

void release_payload(void* cookie) {
  auto* payload = static_cast<BorrowedPayload*>(cookie);
  if (payload == nullptr) {
    return;
  }
  if (payload->releaser != nullptr) {
    EnvScope scope(payload->vm);
    if (JNIEnv* env = scope.env()) {
      env->CallVoidMethod(payload->releaser, payload->release);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        RS_LOGE("releaser threw while returning a codec buffer");
      }
      env->DeleteGlobalRef(payload->releaser);
    }
  }
  delete payload;
}

rs_media_kind to_media_kind(jboolean video) {
  return video ? RS_MEDIA_VIDEO : RS_MEDIA_AUDIO;
}

std::string to_string(JNIEnv* env, jstring value) {
  if (value == nullptr) {
    return {};
  }
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (chars == nullptr) {
    return {};
  }
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeVersion(JNIEnv* env, jobject /*thiz*/) {
  return env->NewStringUTF(rs_version());
}

JNIEXPORT jboolean JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeSupportsTls(JNIEnv* /*env*/,
                                                        jobject /*thiz*/) {
  return rs_websocket_tls_supported() != 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeCreateHub(JNIEnv* /*env*/, jobject /*thiz*/,
                                                      jint highWatermark,
                                                      jint criticalWatermark,
                                                      jint lowWatermark,
                                                      jboolean dropBFrames) {
  rs_hub_config config{};
  config.struct_size = sizeof(rs_hub_config);
  if (highWatermark > 0) {
    config.high_watermark = static_cast<size_t>(highWatermark);
  }
  if (criticalWatermark > 0) {
    config.critical_watermark = static_cast<size_t>(criticalWatermark);
  }
  if (lowWatermark > 0) {
    config.low_watermark = static_cast<size_t>(lowWatermark);
  }
  config.drop_b_frames = dropBFrames == JNI_TRUE ? 1 : 0;
  config.drop_non_key_when_critical = 1;

  rs_hub* hub = rs_hub_create(&config);
  return reinterpret_cast<jlong>(hub);
}

JNIEXPORT void JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeDestroyHub(JNIEnv* /*env*/, jobject /*thiz*/,
                                                       jlong handle) {
  rs_hub_destroy(reinterpret_cast<rs_hub*>(handle));
}

JNIEXPORT jint JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativePublish(JNIEnv* env, jobject /*thiz*/,
                                                    jlong handle, jobject buffer,
                                                    jint offset, jint size,
                                                    jint streamIndex, jlong ptsUs,
                                                    jlong dtsUs, jint flags,
                                                    jboolean video,
                                                    jobject releaser) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr || buffer == nullptr || size <= 0) {
    return RS_ERR_INVALID_ARGUMENT;
  }

  auto* base = static_cast<std::uint8_t*>(env->GetDirectBufferAddress(buffer));
  if (base == nullptr) {
    // Codec output is always a direct buffer; a heap buffer would need a copy,
    // which the recorder deliberately avoids.
    return RS_ERR_INVALID_ARGUMENT;
  }
  const jlong capacity = env->GetDirectBufferCapacity(buffer);
  if (capacity < static_cast<jlong>(offset) + static_cast<jlong>(size)) {
    return RS_ERR_INVALID_ARGUMENT;
  }

  // MediaCodec timestamps are microseconds; RSWire carries milliseconds.
  const std::int64_t pts = static_cast<std::int64_t>(ptsUs / 1000);
  const std::int64_t dts = static_cast<std::int64_t>(dtsUs / 1000);

  auto* payload = new BorrowedPayload();
  if (releaser != nullptr) {
    env->GetJavaVM(&payload->vm);
    payload->releaser = env->NewGlobalRef(releaser);
    jclass klass = env->GetObjectClass(releaser);
    payload->release = env->GetMethodID(klass, "release", "()V");
    env->DeleteLocalRef(klass);
    if (payload->release == nullptr) {
      env->DeleteGlobalRef(payload->releaser);
      payload->releaser = nullptr;
      payload->vm = nullptr;
    }
  }

  rs_packet* packet = rs_packet_create_borrowed(
      base + offset, static_cast<size_t>(size), streamIndex, pts, dts,
      static_cast<uint32_t>(flags), to_media_kind(video),
      payload->releaser != nullptr ? release_payload : nullptr,
      payload->releaser != nullptr ? payload : nullptr);
  if (packet == nullptr) {
    delete payload;
    return RS_ERR_OUT_OF_MEMORY;
  }
  if (payload->releaser == nullptr) {
    // Nothing owns the buffer: release it as soon as the hub is done with it.
    delete payload;
  }

  const rs_status status = rs_hub_publish(hub, packet);
  // The hub took its own reference for the call; ours is now redundant.
  rs_packet_release(packet);
  return status;
}

JNIEXPORT jint JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativePublishCopy(
    JNIEnv* env, jobject /*thiz*/, jlong handle, jbyteArray payload, jint streamIndex,
    jlong ptsUs, jlong dtsUs, jint flags, jboolean video) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr || payload == nullptr) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  const jsize size = env->GetArrayLength(payload);
  jbyte* bytes = env->GetByteArrayElements(payload, nullptr);
  if (bytes == nullptr) {
    return RS_ERR_OUT_OF_MEMORY;
  }
  rs_packet* packet = rs_packet_create(
      reinterpret_cast<const std::uint8_t*>(bytes), static_cast<size_t>(size),
      streamIndex, static_cast<std::int64_t>(ptsUs / 1000),
      static_cast<std::int64_t>(dtsUs / 1000), static_cast<uint32_t>(flags),
      to_media_kind(video));
  env->ReleaseByteArrayElements(payload, bytes, JNI_ABORT);
  if (packet == nullptr) {
    return RS_ERR_OUT_OF_MEMORY;
  }
  const rs_status status = rs_hub_publish(hub, packet);
  rs_packet_release(packet);
  return status;
}

JNIEXPORT jlong JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeAttachRelay(JNIEnv* env, jobject /*thiz*/,
                                                        jlong handle, jstring url,
                                                        jstring token, jint maxQueue,
                                                        jboolean primary) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr || url == nullptr) {
    return -1;
  }
  const std::string url_string = to_string(env, url);
  const std::string token_string = to_string(env, token);

  rs_ws_sink_config config{};
  config.struct_size = sizeof(rs_ws_sink_config);
  config.url = url_string.c_str();
  config.token = token_string.empty() ? nullptr : token_string.c_str();
  config.max_queue = maxQueue > 0 ? static_cast<size_t>(maxQueue) : 0;

  rs_sink* sink = nullptr;
  const rs_status status = rs_hub_add_websocket_sink(
      hub, &config, primary == JNI_TRUE ? RS_SINK_PRIMARY : RS_SINK_SECONDARY, &sink);
  if (status != RS_OK) {
    RS_LOGE("attach relay failed: %s: %s", rs_status_string(status),
            rs_hub_last_error(hub));
    return -1;
  }
  return reinterpret_cast<jlong>(sink);
}

JNIEXPORT jint JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeDetachRelay(JNIEnv* /*env*/, jobject /*thiz*/,
                                                        jlong handle, jlong sink) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr || sink == 0) {
    return RS_ERR_INVALID_ARGUMENT;
  }
  return rs_hub_remove_sink(hub, reinterpret_cast<rs_sink*>(sink));
}

JNIEXPORT jboolean JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeRelayStats(JNIEnv* env, jobject /*thiz*/,
                                                       jlong handle, jlong sink,
                                                       jlongArray out) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr || sink == 0 || out == nullptr || env->GetArrayLength(out) < 7) {
    return JNI_FALSE;
  }
  rs_ws_stats ws{};
  ws.struct_size = sizeof(rs_ws_stats);
  rs_sink_stats hub_stats{};
  hub_stats.struct_size = sizeof(rs_sink_stats);
  auto* sink_handle = reinterpret_cast<rs_sink*>(sink);
  if (rs_hub_get_ws_stats(hub, sink_handle, &ws) != RS_OK) {
    return JNI_FALSE;
  }
  rs_hub_get_sink_stats(hub, sink_handle, &hub_stats);

  const jlong values[7] = {
      ws.connected ? 1LL : 0LL,
      static_cast<jlong>(ws.enqueued),
      static_cast<jlong>(ws.sent),
      static_cast<jlong>(ws.failed),
      static_cast<jlong>(hub_stats.dropped),
      static_cast<jlong>(ws.queue_depth),
      static_cast<jlong>(ws.peak_queue_depth),
  };
  env->SetLongArrayRegion(out, 0, 7, values);
  return JNI_TRUE;
}

JNIEXPORT jstring JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeLastError(JNIEnv* env, jobject /*thiz*/,
                                                      jlong handle) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  if (hub == nullptr) {
    return env->NewStringUTF("");
  }
  return env->NewStringUTF(rs_hub_last_error(hub));
}

JNIEXPORT jint JNICALL
Java_com_m5dev_resaitrea_live_HubNative_nativeSinkCount(JNIEnv* /*env*/, jobject /*thiz*/,
                                                      jlong handle) {
  auto* hub = reinterpret_cast<rs_hub*>(handle);
  return hub == nullptr ? 0 : static_cast<jint>(rs_hub_sink_count(hub));
}

}  // extern "C"
