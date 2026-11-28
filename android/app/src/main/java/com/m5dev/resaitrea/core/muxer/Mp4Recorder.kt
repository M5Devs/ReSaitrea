// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core.muxer

import java.nio.ByteBuffer

/**
 * Owns the rules that keep a recording playable.
 *
 * The encoders hand over formats and samples from two threads, so everything
 * here is under one lock and the muxer is driven through [MuxerBackend]:
 *
 *  1. Tracks are added only while the muxer is not started.
 *  2. `start()` happens once, after every expected track reported a format with
 *     usable codec config - never on the first track, because a track added
 *     after `start()` is silently dropped by `MediaMuxer` and a file with a
 *     single track but a second track's expectations is what players choke on.
 *  3. Presentation timestamps are clamped to strictly increasing values per
 *     track. A pause/resume, a B-frame reorder or an encoder restart can hand
 *     back a timestamp that is lower than the previous one, and `MediaMuxer`
 *     throws on that - the exception used to be swallowed, which left the file
 *     without a `moov` and corrupted.
 *  4. `stop()` runs before `release()`, always, including after a failed write,
 *     so the sample index is flushed.
 */
class Mp4Recorder(
    private val backend: MuxerBackend,
    private val expectAudio: Boolean,
) {
    /** What the session did, so callers can report instead of guessing. */
    data class Result(
        val started: Boolean,
        val stopped: Boolean,
        val samples: Long,
        val bytes: Long,
        val clampedTimestamps: Long,
        val droppedSamples: Long,
        val error: String?,
    ) {
        val ok: Boolean get() = started && stopped && error == null && samples > 0
    }

    private val lock = Any()
    private var started = false
    private var finished = false
    private var videoTrack = -1
    private var audioTrack = -1
    private var audioSkipped = false
    private var samples = 0L
    private var bytes = 0L
    private var clamped = 0L
    private var dropped = 0L
    private var error: String? = null
    private val lastPtsUs = HashMap<Int, Long>()

    val isStarted: Boolean get() = synchronized(lock) { started }
    val isFinished: Boolean get() = synchronized(lock) { finished }
    val trackCount: Int get() = synchronized(lock) {
        (if (videoTrack >= 0) 1 else 0) + (if (audioTrack >= 0) 1 else 0)
    }
    val videoTrackIndex: Int get() = synchronized(lock) { videoTrack }
    val audioTrackIndex: Int get() = synchronized(lock) { audioTrack }
    val sampleCount: Long get() = synchronized(lock) { samples }
    val byteCount: Long get() = synchronized(lock) { bytes }

    /**
     * Adds the video track. Returns its index, or -1 when the format cannot be
     * muxed (no SPS/PPS) or the muxer already started.
     */
    fun addVideoTrack(format: TrackFormat): Int = synchronized(lock) {
        if (videoTrack >= 0) return videoTrack
        if (started) return reject("video track arrived after the muxer started")
        if (!format.isVideo) return reject("not a video format: ${format.mime}")
        if (!format.hasCodecConfig) return reject("video format without SPS/PPS")
        videoTrack = backend.addTrack(format)
        maybeStartLocked()
        videoTrack
    }

    /** Adds the audio track; returns -1 when it arrived too late or is unusable. */
    fun addAudioTrack(format: TrackFormat): Int = synchronized(lock) {
        if (audioTrack >= 0) return audioTrack
        if (started) return reject("audio track arrived after the muxer started")
        if (!format.isAudio) return reject("not an audio format: ${format.mime}")
        if (!format.hasCodecConfig) return reject("audio format without codec config")
        audioTrack = backend.addTrack(format)
        maybeStartLocked()
        audioTrack
    }

    /**
     * Declares that there will be no audio track. Safe to call at any point
     * before the audio format arrives; a late audio track is then rejected
     * instead of corrupting a started muxer.
     */
    fun skipAudio() = synchronized(lock) {
        audioSkipped = true
        if (started) {
            return@synchronized
        }
        maybeStartLocked()
    }

    private fun maybeStartLocked() {
        if (started || finished || error != null) return
        if (videoTrack < 0) return
        if (expectAudio && audioTrack < 0 && !audioSkipped) return
        try {
            backend.start()
            started = true
        } catch (failure: Exception) {
            error = "muxer start failed: ${failure.message}"
        }
    }

    /**
     * Writes one encoded sample. [ptsUs] is already pause-compensated; it is
     * clamped so the track is strictly increasing.
     */
    fun write(
        buffer: ByteBuffer,
        offset: Int,
        size: Int,
        ptsUs: Long,
        flags: Int,
        isVideo: Boolean,
    ): Boolean = synchronized(lock) {
        if (finished || !started) {
            dropped++
            return false
        }
        if (size <= 0) return false
        if (flags and SampleFlags.CODE_CONFIG != 0) {
            // Codec config travels in the track format; writing it as a sample
            // produces a zero-duration entry some players refuse to open.
            return false
        }
        val track = if (isVideo) videoTrack else audioTrack
        if (track < 0) {
            dropped++
            return false
        }
        val last = lastPtsUs[track]
        var pts = ptsUs.coerceAtLeast(0L)
        if (last != null && pts <= last) {
            pts = last + 1
            clamped++
        }
        return try {
            backend.writeSampleData(track, buffer, offset, size, pts, flags)
            lastPtsUs[track] = pts
            samples++
            bytes += size
            true
        } catch (failure: Exception) {
            if (error == null) error = "writeSampleData failed: ${failure.message}"
            dropped++
            false
        }
    }

    /**
     * Stops and releases the muxer in that order. Safe to call twice, and safe
     * after a failed write: `stop()` is what writes the `moov` atom, so it must
     * run even when nothing was written.
     */
    fun finish(): Result = synchronized(lock) {
        if (finished) return snapshot(stopped = true)
        finished = true
        var stopped = false
        if (started) {
            try {
                backend.stop()
                stopped = true
            } catch (failure: Exception) {
                if (error == null) error = "muxer stop failed: ${failure.message}"
            }
        }
        try {
            backend.release()
        } catch (failure: Exception) {
            if (error == null) error = "muxer release failed: ${failure.message}"
        }
        started = false
        snapshot(stopped)
    }

    private fun snapshot(stopped: Boolean) = Result(
        started = samples > 0 || stopped,
        stopped = stopped,
        samples = samples,
        bytes = bytes,
        clampedTimestamps = clamped,
        droppedSamples = dropped,
        error = error,
    )

    private fun reject(message: String): Int {
        if (error == null) error = message
        return -1
    }

    val lastError: String? get() = synchronized(lock) { error }
}
