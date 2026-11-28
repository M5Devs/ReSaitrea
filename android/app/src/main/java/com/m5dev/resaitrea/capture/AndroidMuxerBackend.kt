// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaMuxer
import com.m5dev.resaitrea.core.muxer.MuxerBackend
import com.m5dev.resaitrea.core.muxer.SampleFlags
import com.m5dev.resaitrea.core.muxer.TrackFormat
import java.io.FileDescriptor
import java.nio.ByteBuffer

/** The production [MuxerBackend]: a real `MediaMuxer` over a file or an fd. */
class AndroidMuxerBackend private constructor(
    private val muxer: MediaMuxer,
) : MuxerBackend {

    override fun addTrack(format: TrackFormat): Int = muxer.addTrack(format.toMediaFormat())

    override fun start() = muxer.start()

    override fun writeSampleData(
        track: Int,
        buffer: ByteBuffer,
        offset: Int,
        size: Int,
        presentationTimeUs: Long,
        flags: Int,
    ) {
        val info = MediaCodec.BufferInfo().apply {
            set(offset, size, presentationTimeUs, flags)
        }
        buffer.position(offset)
        buffer.limit(offset + size)
        muxer.writeSampleData(track, buffer, info)
    }

    override fun stop() = muxer.stop()

    override fun release() = muxer.release()

    companion object {
        fun forFile(path: String): AndroidMuxerBackend =
            AndroidMuxerBackend(
                MediaMuxer(path, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4),
            )

        /**
         * Records straight into a `MediaStore` pending row. `MediaMuxer` writes
         * the `moov` atom on stop, so the descriptor must stay open until then.
         */
        fun forDescriptor(descriptor: FileDescriptor): AndroidMuxerBackend =
            AndroidMuxerBackend(
                MediaMuxer(descriptor, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4),
            )
    }
}

/** Copies the codec-specific data out of a `MediaFormat` into a [TrackFormat]. */
fun MediaFormat.toTrackFormat(frameRate: Int = 0): TrackFormat? {
    val mime = runCatching { getString(MediaFormat.KEY_MIME) }.getOrNull() ?: return null
    return TrackFormat(
        mime = mime,
        width = intOrZero(MediaFormat.KEY_WIDTH),
        height = intOrZero(MediaFormat.KEY_HEIGHT),
        sampleRate = intOrZero(MediaFormat.KEY_SAMPLE_RATE),
        channelCount = intOrZero(MediaFormat.KEY_CHANNEL_COUNT),
        csd0 = bytesOf("csd-0"),
        csd1 = bytesOf("csd-1"),
        frameRate = frameRate,
    )
}

fun TrackFormat.toMediaFormat(): MediaFormat {
    val format = if (isVideo) {
        MediaFormat.createVideoFormat(mime, width.coerceAtLeast(2), height.coerceAtLeast(2)).apply {
            if (frameRate > 0) setInteger(MediaFormat.KEY_FRAME_RATE, frameRate)
        }
    } else {
        MediaFormat.createAudioFormat(
            mime,
            sampleRate.coerceAtLeast(1),
            channelCount.coerceAtLeast(1),
        )
    }
    csd0?.let { format.setByteBuffer("csd-0", ByteBuffer.wrap(it)) }
    csd1?.let { format.setByteBuffer("csd-1", ByteBuffer.wrap(it)) }
    return format
}

private fun MediaFormat.intOrZero(key: String): Int =
    runCatching { getInteger(key) }.getOrDefault(0)

private fun MediaFormat.bytesOf(key: String): ByteArray? {
    if (!containsKey(key)) return null
    val value = runCatching { getByteBuffer(key) }.getOrNull() ?: return null
    return value.duplicate().let { buffer ->
        ByteArray(buffer.remaining()).also { buffer.get(it) }
    }
}

/** Maps `MediaCodec` buffer flags onto the backend's neutral [SampleFlags]. */
fun Int.toSampleFlags(): Int {
    var flags = 0
    if (this and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0) flags = flags or SampleFlags.KEY_FRAME
    if (this and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
        flags = flags or SampleFlags.CODE_CONFIG
    }
    return flags
}
