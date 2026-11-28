/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) ReSaitrea contributors.
 *
 * ReSaitrea core C ABI.
 *
 * Stable, C++-free surface used by the Kotlin/JNI layer (android/) and the OBS
 * plugin (obs-plugin/). Every handle is opaque and owned by the caller unless
 * stated otherwise. Handles are reference counted where a packet can outlive
 * the call that produced it.
 *
 * Threading: rs_hub_publish() and rs_hub_add_sink()/rs_hub_remove_sink() may be
 * called from any thread. Sink callbacks are invoked on the publishing thread
 * and must be thread-safe.
 *
 * Zero-copy: the rs_packet* handed to a sink callback is the same handle that
 * was passed to rs_hub_publish(), so a sink can retain it and share the encoded
 * buffer without any copy.
 */

#ifndef RESAITREA_C_API_H
#define RESAITREA_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(RESAITREA_CORE_EXPORTS)
#    define RS_API __declspec(dllexport)
#  else
#    define RS_API __declspec(dllimport)
#  endif
#else
#  if defined(__GNUC__) || defined(__clang__)
#    define RS_API __attribute__((visibility("default")))
#  else
#    define RS_API
#  endif
#endif

/* ------------------------------------------------------------------------- */
/* Types                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct rs_packet rs_packet; /* immutable encoded frame, ref counted */
typedef struct rs_hub rs_hub;       /* packet fan-out hub */
typedef struct rs_sink rs_sink;     /* attached sink, owned by its hub */

typedef enum rs_status {
  RS_OK = 0,
  RS_ERR_INVALID_ARGUMENT = -1,
  RS_ERR_OUT_OF_MEMORY = -2,
  RS_ERR_SINK_EXISTS = -3,
  RS_ERR_PRIMARY_EXISTS = -4,
  RS_ERR_SINK_NOT_FOUND = -5,
  RS_ERR_UNSUPPORTED = -6,
  RS_ERR_TRANSPORT = -7, /* the sink could not be created or connected */
} rs_status;

typedef enum rs_media_kind {
  RS_MEDIA_VIDEO = 0,
  RS_MEDIA_AUDIO = 1,
  RS_MEDIA_DATA = 2,
} rs_media_kind;

typedef enum rs_sink_role {
  RS_SINK_SECONDARY = 0, /* may have B-frames shed under backpressure */
  RS_SINK_PRIMARY = 1,   /* always receives every packet */
} rs_sink_role;

/* rs_packet_flags bitmask. */
enum {
  RS_PACKET_FLAG_NONE = 0u,
  RS_PACKET_FLAG_KEYFRAME = 1u << 0,
  RS_PACKET_FLAG_BFRAME = 1u << 1,
};

/* ------------------------------------------------------------------------- */
/* Version / diagnostics                                                      */
/* ------------------------------------------------------------------------- */

RS_API const char* rs_version(void);
RS_API const char* rs_status_string(rs_status status);

/* ------------------------------------------------------------------------- */
/* Encoded packets                                                            */
/* ------------------------------------------------------------------------- */

/* Creates a packet, copying `size` bytes from `data` (data may be NULL when
 * size == 0). Returns NULL on invalid arguments or allocation failure. */
RS_API rs_packet* rs_packet_create(const uint8_t* data, size_t size,
                                   int32_t stream_index, int64_t pts,
                                   int64_t dts, uint32_t flags,
                                   rs_media_kind kind);

/* Wraps a borrowed payload pointer without copying. The buffer must stay valid
 * until the returned packet is released; `release_cookie` is passed to
 * `release_fn` exactly once when the last reference goes away (either may be
 * NULL when no ownership transfer is needed). */
typedef void (*rs_payload_release_fn)(void* release_cookie);

RS_API rs_packet* rs_packet_create_borrowed(const uint8_t* data, size_t size,
                                            int32_t stream_index, int64_t pts,
                                            int64_t dts, uint32_t flags,
                                            rs_media_kind kind,
                                            rs_payload_release_fn release_fn,
                                            void* release_cookie);

RS_API rs_packet* rs_packet_retain(rs_packet* packet);
RS_API void rs_packet_release(rs_packet* packet);

RS_API const uint8_t* rs_packet_data(const rs_packet* packet);
RS_API size_t rs_packet_size(const rs_packet* packet);
RS_API int32_t rs_packet_stream_index(const rs_packet* packet);
RS_API int64_t rs_packet_pts(const rs_packet* packet);
RS_API int64_t rs_packet_dts(const rs_packet* packet);
RS_API uint32_t rs_packet_flags(const rs_packet* packet);
RS_API int rs_packet_is_keyframe(const rs_packet* packet);
RS_API int rs_packet_is_bframe(const rs_packet* packet);
RS_API rs_media_kind rs_packet_media_kind(const rs_packet* packet);
RS_API int rs_packet_refcount(const rs_packet* packet);

/* ------------------------------------------------------------------------- */
/* Hub                                                                        */
/* ------------------------------------------------------------------------- */

typedef struct rs_hub_config {
  size_t struct_size;          /* set to sizeof(rs_hub_config) */
  size_t high_watermark;       /* queue depth that starts congestion */
  size_t critical_watermark;   /* queue depth that sheds all non-key frames */
  size_t low_watermark;        /* queue depth that clears congestion */
  int drop_b_frames;           /* 0/1: shed B-frames while congested */
  int drop_non_key_when_critical; /* 0/1: shed all non-key frames at critical */
} rs_hub_config;

/* Fills `out` with the default scheduler configuration. */
RS_API rs_status rs_hub_default_config(rs_hub_config* out);

/* Creates a hub. `config` may be NULL for defaults. */
RS_API rs_hub* rs_hub_create(const rs_hub_config* config);
RS_API void rs_hub_destroy(rs_hub* hub);

typedef struct rs_hub_stats {
  size_t struct_size;
  uint64_t packets_published;
  uint64_t packets_forwarded;
  uint64_t packets_dropped;
  uint64_t packets_refused;
  size_t sink_count;
} rs_hub_stats;

RS_API rs_status rs_hub_get_stats(const rs_hub* hub, rs_hub_stats* out);

typedef struct rs_sink_stats {
  size_t struct_size;
  rs_sink_role role;
  uint64_t delivered;
  uint64_t dropped;
  uint64_t refused;
  size_t queue_depth;
  int congested;
} rs_sink_stats;

RS_API rs_status rs_hub_get_sink_stats(const rs_hub* hub, const rs_sink* sink,
                                       rs_sink_stats* out);
RS_API rs_status rs_hub_set_sink_role(rs_hub* hub, rs_sink* sink,
                                      rs_sink_role role);
RS_API size_t rs_hub_sink_count(const rs_hub* hub);

/* ------------------------------------------------------------------------- */
/* Sinks                                                                      */
/* ------------------------------------------------------------------------- */

/* Delivers one packet. Return 0 to accept, non-zero to refuse. The packet
 * pointer stays valid for the duration of the call and may be retained. */
typedef int (*rs_sink_deliver_fn)(void* user_data, const rs_packet* packet);

/* Optional backpressure probe; return the current send-queue depth. */
typedef size_t (*rs_sink_queue_depth_fn)(void* user_data);

/* Optional cleanup, invoked once when the sink is detached or the hub is
 * destroyed. */
typedef void (*rs_sink_destroy_fn)(void* user_data);

typedef struct rs_sink_callbacks {
  size_t struct_size;             /* set to sizeof(rs_sink_callbacks) */
  rs_sink_deliver_fn deliver;     /* required */
  rs_sink_queue_depth_fn queue_depth; /* optional, may be NULL */
  rs_sink_destroy_fn destroy;     /* optional, may be NULL */
  void* user_data;
} rs_sink_callbacks;

/* Attaches a sink. On success `out_sink` (optional) receives a handle owned by
 * the hub; do not free it. The handle is invalidated by rs_hub_remove_sink()
 * or rs_hub_destroy(). */
RS_API rs_status rs_hub_add_sink(rs_hub* hub, const rs_sink_callbacks* callbacks,
                                 rs_sink_role role, rs_sink** out_sink);

/* Detaches a sink; its destroy callback runs and its stats are dropped. */
RS_API rs_status rs_hub_remove_sink(rs_hub* hub, rs_sink* sink);

/* Fans a packet out to every attached sink. The hub keeps its own reference
 * only for the duration of the call; the caller still owns its handle. */
RS_API rs_status rs_hub_publish(rs_hub* hub, const rs_packet* packet);

/* Last transport error reported by this hub (empty string when there is none).
 * Valid until the next call that touches the hub's transport state. */
RS_API const char* rs_hub_last_error(const rs_hub* hub);

/* ------------------------------------------------------------------------- */
/* Built-in WebSocket sink (the RSWire tunnel)                                */
/* ------------------------------------------------------------------------- */

/* Lets an embedder (Android/JNI, C consumers) attach the library's own
 * WebSocketSink without reimplementing the transport. Available when the
 * library was built with RESAITREA_ENABLE_WEBSOCKET; returns RS_ERR_UNSUPPORTED
 * otherwise. */
typedef struct rs_ws_sink_config {
  size_t struct_size;  /* set to sizeof(rs_ws_sink_config) */
  const char* url;     /* ws://host:port/path or wss://host/path */
  const char* token;   /* optional, appended as ?token=... */
  size_t max_queue;    /* outgoing queue depth; 0 = library default */
  /* TLS material for wss://. All optional: NULL means "system trust store"
   * for ca_file, and no client certificate for the other two. Paths are PEM. */
  const char* tls_ca_file;
  const char* tls_client_cert_file;
  const char* tls_client_key_file;
  int tls_insecure_skip_verify; /* 1 = no certificate check (tests only) */
} rs_ws_sink_config;

/* 1 when this build can open wss:// tunnels (a TLS backend is compiled in),
 * 0 for ws://-only builds. Independent of RESAITREA_ENABLE_WEBSOCKET. */
RS_API int rs_websocket_tls_supported(void);

typedef struct rs_ws_stats {
  size_t struct_size;
  int connected;             /* 1 while the socket is open */
  uint64_t enqueued;         /* packets accepted into the send queue */
  uint64_t sent;             /* packets written to the socket */
  uint64_t failed;           /* packets the transport rejected */
  size_t queue_depth;        /* current backlog (the backpressure signal) */
  size_t peak_queue_depth;   /* high-water mark since attach */
} rs_ws_stats;

/* Attaches and starts a WebSocket sink. `out_sink` receives a hub-owned handle
 * usable with the rs_hub_*_sink* functions. */
RS_API rs_status rs_hub_add_websocket_sink(rs_hub* hub,
                                          const rs_ws_sink_config* config,
                                          rs_sink_role role,
                                          rs_sink** out_sink);

/* Transport statistics for a sink created by rs_hub_add_websocket_sink().
 * Returns RS_ERR_UNSUPPORTED when the sink is a plain callback sink. */
RS_API rs_status rs_hub_get_ws_stats(const rs_hub* hub, const rs_sink* sink,
                                     rs_ws_stats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* RESAITREA_C_API_H */
