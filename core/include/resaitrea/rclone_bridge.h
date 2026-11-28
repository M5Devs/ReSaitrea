// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_RCLONE_BRIDGE_H
#define RESAITREA_RCLONE_BRIDGE_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace resaitrea {

class PacketHub;

// Cloud storage bridge, phase one: staging media where the relay can reach it.
//
// The relay daemon runs next to rclone (a single static binary) and lets it
// serve a remote over plain HTTP on loopback. Nothing else in the pipeline
// learns about S3/Drive/WebDAV credentials: rclone owns them in its own config
// file, and the tunnel/RTMP code only ever sees `http://127.0.0.1:PORT/...`.
//
// The bridge can either:
//   * Own a process: start `rclone serve http <remote:path>` on a free port and
//     stop it in stop() (the common case for a container).
//   * Attach to one: `attach_to` an existing base URL, e.g. an rclone instance
//     started by the supervisor, or an object-store gateway with an equivalent
//     HTTP surface.
//
// This header deliberately has no TLS/JSON types in its interface so the
// Android app (which never links it) can keep including it harmlessly.
struct RcloneBridgeConfig {
  // rclone binary to run. Empty means "search PATH" (and the usual install
  // locations) at start() time.
  std::string binary = "rclone";
  // Remote spec handed to `rclone serve http`, e.g. ":local:/srv/media" or
  // "s3:my-bucket/live". Required when the bridge owns the process.
  std::string remote = ":local:/srv/resaitrea";
  // Extra flags for `rclone serve http` (e.g. --read-only, --addr).
  std::vector<std::string> serve_arguments;
  // Bind address; loopback by default so the staging area is not public.
  std::string bind_host = "127.0.0.1";
  // 0 = pick a free port.
  int port = 0;
  // How long to wait for the server to answer / before giving up.
  std::chrono::milliseconds startup_timeout{10000};
  // Stderr lines kept for diagnostics (rclone logs everything there).
  std::size_t stderr_tail_lines = 40;
};

// Bytes of one file: `data`/`size` point into the bridge's buffer and are only
// valid for the duration of the callback. Returning false aborts the transfer.
using ChunkHandler =
    std::function<bool(const std::uint8_t* data, std::size_t size)>;

struct RcloneFile {
  std::string path;  // relative to the served root, '/'-separated
  std::uint64_t size = 0;
  std::string modified;  // RFC3339 as reported by rclone, may be empty
  bool is_dir = false;
  bool is_media = false;  // extension matches the media allow-list
};

struct RcloneBridgeStats {
  std::uint64_t requests = 0;
  std::uint64_t bytes = 0;
  std::uint64_t failures = 0;
  std::uint64_t spawned = 0;  // processes started over the bridge lifetime
};

class RcloneBridge {
 public:
  explicit RcloneBridge(RcloneBridgeConfig config = {});
  ~RcloneBridge();

  RcloneBridge(const RcloneBridge&) = delete;
  RcloneBridge& operator=(const RcloneBridge&) = delete;

  // Starts `rclone serve http` (when a remote is configured) and waits until
  // the staging area answers, so a caller can fetch immediately afterwards.
  bool start(std::string* error = nullptr);
  void stop();

  // Uses an already running server instead of spawning one. Clears `remote`.
  bool attach_to(std::string base_url, std::string* error = nullptr);

  [[nodiscard]] bool running() const;
  // "http://127.0.0.1:PORT", or the attached base URL. Empty when stopped.
  [[nodiscard]] std::string base_url() const;
  [[nodiscard]] int port() const;
  [[nodiscard]] std::string last_error() const;
  // Tail of rclone's stderr, newest last: what to attach to a crash report.
  [[nodiscard]] std::string stderr_tail() const;
  [[nodiscard]] RcloneBridgeStats stats() const;

  // Resolves a remote-relative path to a fetch URL. Path separators are
  // normalised and each segment is percent-encoded, so media names with
  // spaces, '#' or '?' work.
  [[nodiscard]] std::string url_for(const std::string& relative_path) const;

  // Streams one file through `on_chunk`. Handles Content-Length and chunked
  // bodies; returns false (and sets last_error) on 404, refused connections,
  // truncated bodies and handler aborts.
  bool fetch(const std::string& relative_path, const ChunkHandler& on_chunk);

  // Lists the staging area (rclone `lsjson`). Entries appear in rclone's order;
  // `is_media` is set for extensions the ingest understands.
  bool list(const std::string& relative_path, std::vector<RcloneFile>& out,
            std::string* error = nullptr);

  // True when `path` looks like something the ingest can demux.
  [[nodiscard]] static bool looks_like_media(const std::string& path);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Phase two: pulls media out of the staging area and publishes it into a hub,
// so a playlist or a finished recording can be "played" to the same targets a
// live device feeds. Needs the FFmpeg demuxer (RESAITREA_HAS_FFMPEG).
struct RcloneIngestConfig {
  // Remote-relative file. HLS playlists (.m3u8) and transport streams work
  // because FFmpeg opens the loopback URL, not a local path.
  std::string path;
  // Publish at wall-clock speed (a file becomes a "live" source) or as fast as
  // the demuxer produces packets. Tests and file-to-file copies want false.
  bool pace_realtime = true;
  // Restart from the beginning when the end is reached (a looping virtual
  // camera). Ignored when `iterations` is set.
  bool loop = false;
  // 0 = forever-ish (until quit()), otherwise stop after that many passes.
  int iterations = 0;
  // Highest PTS handed to the hub before the ingest stops, 0 = no limit.
  std::int64_t duration_ms = 0;
  // Back-off between failed open attempts.
  std::chrono::milliseconds retry_delay{500};
};

struct RcloneIngestStats {
  std::uint64_t opened = 0;     // passes that produced packets
  std::uint64_t packets = 0;    // packets published
  std::uint64_t bytes = 0;
  std::uint64_t failed = 0;     // passes that could not be opened
};

class RcloneMediaIngest {
 public:
  RcloneMediaIngest(RcloneBridge& bridge, RcloneIngestConfig config);
  ~RcloneMediaIngest();

  RcloneMediaIngest(const RcloneMediaIngest&) = delete;
  RcloneMediaIngest& operator=(const RcloneMediaIngest&) = delete;

  // Demuxes the source and publishes to `hub` until the file ends, `quit()`
  // returns true, or the iteration limit is reached. Blocking: run it on its
  // own thread. Returns false when the source could not be opened at all.
  bool pump(PacketHub& hub, const std::function<bool()>& quit = {});
  void quit();

  [[nodiscard]] RcloneIngestStats stats() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace resaitrea

#endif  // RESAITREA_RCLONE_BRIDGE_H
