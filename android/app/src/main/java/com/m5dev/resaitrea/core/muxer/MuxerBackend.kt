// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core.muxer

/**
 * The `MediaMuxer` surface this module needs, expressed in plain Kotlin so the
 * recording rules can be unit-tested on the JVM.
 *
 * `MediaMuxer` is not thread-safe, allocates a file descriptor at construction
 * and only finalises the `moov` atom in `stop()`, so the rules around when
 * `start`, `writeSampleData`, `stop` and `release` are called decide whether the
 * MP4 plays at all. Those rules live in [Mp4Recorder]; this interface lets a
 * test drive them with a fake while Android drives them with a real muxer.
 */
interface MuxerBackend {
    /** Adds a track and returns its index. Throws if called after [start]. */
    fun addTrack(format: TrackFormat): Int

    fun start()

    /**
     * Writes one sample. [offset]/[size] describe the sample inside [buffer];
     * the implementation must not retain the buffer after returning.
     */
    fun writeSampleData(
        track: Int,
        buffer: java.nio.ByteBuffer,
        offset: Int,
        size: Int,
        presentationTimeUs: Long,
        flags: Int,
    )

    fun stop()

    fun release()
}

/** Sample flags, mirroring `MediaCodec.BUFFER_FLAG_*` so no Android type leaks. */
object SampleFlags {
    const val KEY_FRAME = 0x1
    const val CODE_CONFIG = 0x2
}

/**
 * Track description independent of `android.media.MediaFormat`.
 *
 * `csd0`/`csd1` are the codec-specific data (`csd-0` = SPS, `csd-1` = PPS for
 * H.264). A format without them cannot be muxed: the resulting file would have
 * samples no decoder can configure from, which is one of the ways a "recorded"
 * MP4 ends up unplayable.
 */
data class TrackFormat(
    val mime: String,
    val width: Int = 0,
    val height: Int = 0,
    val sampleRate: Int = 0,
    val channelCount: Int = 0,
    val csd0: ByteArray? = null,
    val csd1: ByteArray? = null,
    val frameRate: Int = 0,
) {
    val isVideo: Boolean get() = mime.startsWith("video/")
    val isAudio: Boolean get() = mime.startsWith("audio/")

    /** Video needs SPS+PPS, AAC needs its AudioSpecificConfig in `csd-0`. */
    val hasCodecConfig: Boolean
        get() = when {
            isVideo -> csd0 != null && csd0.isNotEmpty() && csd1 != null && csd1.isNotEmpty()
            isAudio -> csd0 != null && csd0.isNotEmpty()
            else -> false
        }

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is TrackFormat) return false
        return mime == other.mime &&
            width == other.width &&
            height == other.height &&
            sampleRate == other.sampleRate &&
            channelCount == other.channelCount &&
            csd0.contentEquals(other.csd0) &&
            csd1.contentEquals(other.csd1) &&
            frameRate == other.frameRate
    }

    override fun hashCode(): Int {
        var result = mime.hashCode()
        result = 31 * result + width
        result = 31 * result + height
        result = 31 * result + sampleRate
        result = 31 * result + channelCount
        result = 31 * result + (csd0?.contentHashCode() ?: 0)
        result = 31 * result + (csd1?.contentHashCode() ?: 0)
        result = 31 * result + frameRate
        return result
    }
}
