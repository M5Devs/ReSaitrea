// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.util.Log
import android.view.Surface
import com.m5dev.resaitrea.core.EncoderSettings
import java.util.concurrent.atomic.AtomicBoolean

/** Receives one encoded frame. The handler must return the buffer to the codec. */
fun interface VideoFrameHandler {
    fun onFrame(
        codec: MediaCodec,
        index: Int,
        buffer: java.nio.ByteBuffer,
        info: MediaCodec.BufferInfo,
        keyframe: Boolean,
    )
}

/**
 * H.264 encoder fed by a `Surface` (the `VirtualDisplay` renders straight into
 * it, so frames never pass through the CPU).
 *
 * [stop] signals end-of-stream and waits for the encoder to emit everything it
 * holds before the codec is torn down. Skipping that drops the tail of every
 * take - the last seconds, and often the final keyframe a player needs to find
 * the end of the file.
 */
class VideoEncoder(
    private val settings: EncoderSettings,
    private val onFormat: (MediaFormat) -> Unit,
    private val onFrame: VideoFrameHandler,
) {
    private var codec: MediaCodec? = null
    private var inputSurface: Surface? = null
    private var thread: Thread? = null
    private val running = AtomicBoolean(false)
    private val endOfStreamSeen = AtomicBoolean(false)
    private val suspended = AtomicBoolean(false)
    private var firstFrameLogged = false

    var configuredWidth = 0
        private set
    var configuredHeight = 0
        private set

    val surface: Surface? get() = inputSurface
    val started: Boolean get() = codec != null

    /** Creates the codec and its input surface. Throws on unsupported settings. */
    fun prepare(): Surface {
        val size = EncoderSettings.scaledToFit(settings.width, settings.height, settings.height)
        configuredWidth = size.first
        configuredHeight = size.second

        val format = MediaFormat.createVideoFormat(MIME_TYPE, configuredWidth, configuredHeight).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, settings.bitrateKbps * 1000)
            setInteger(MediaFormat.KEY_FRAME_RATE, settings.fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, settings.keyframeIntervalSeconds())
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 0)
            trySetInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)
            trySetInteger(MediaFormat.KEY_PRIORITY, 0)
            // Starts every IDR with SPS/PPS so the relay can onboard late viewers.
            if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.Q) {
                setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1)
            }
        }

        val encoder = MediaCodec.createEncoderByType(MIME_TYPE)
        encoder.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        val surface = encoder.createInputSurface()
        codec = encoder
        inputSurface = surface
        return surface
    }

    fun start() {
        val encoder = codec ?: error("prepare() first")
        encoder.start()
        running.set(true)
        thread = Thread({ drainLoop(encoder) }, "rs-video-drain").apply { start() }
    }

    fun requestKeyFrame() {
        val encoder = codec ?: return
        try {
            val params = android.os.Bundle().apply {
                putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            }
            encoder.setParameters(params)
        } catch (error: IllegalStateException) {
            Log.w(TAG, "requestKeyFrame failed", error)
        }
    }

    /** Pauses output without tearing the codec down; the timeline is patched by the clock. */
    fun setSuspended(value: Boolean) {
        val encoder = codec ?: return
        if (suspended.getAndSet(value) == value) return
        try {
            val params = android.os.Bundle().apply {
                putInt(MediaCodec.PARAMETER_KEY_SUSPEND, if (value) 1 else 0)
            }
            encoder.setParameters(params)
            if (!value) requestKeyFrame()
        } catch (error: IllegalStateException) {
            Log.w(TAG, "setSuspended($value) failed", error)
        }
    }

    private fun drainLoop(encoder: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        while (running.get()) {
            try {
                val index = encoder.dequeueOutputBuffer(info, DEQUEUE_TIMEOUT_US)
                when {
                    index == MediaCodec.INFO_TRY_AGAIN_LATER -> Unit
                    index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        val format = encoder.outputFormat
                        Log.i(TAG, "video format ${format.getString(MediaFormat.KEY_MIME)} " +
                            "${format.getIntegerOrDefault(MediaFormat.KEY_WIDTH, configuredWidth)}x" +
                            "${format.getIntegerOrDefault(MediaFormat.KEY_HEIGHT, configuredHeight)}")
                        onFormat(format)
                    }
                    index >= 0 -> {
                        val eos = info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0
                        handleOutput(encoder, index, info)
                        if (eos) {
                            endOfStreamSeen.set(true)
                            break
                        }
                    }
                }
            } catch (error: IllegalStateException) {
                if (running.get()) {
                    Log.e(TAG, "video drain failed", error)
                }
                break
            }
        }
        Log.i(TAG, "video drain finished (eos=${endOfStreamSeen.get()})")
    }

    private fun handleOutput(encoder: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
        val buffer = encoder.getOutputBuffer(index)
        if (buffer == null || info.size == 0) {
            encoder.releaseOutputBuffer(index, false)
            return
        }
        buffer.position(info.offset)
        buffer.limit(info.offset + info.size)
        val keyframe = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
        if (!firstFrameLogged) {
            firstFrameLogged = true
            Log.i(TAG, "first video frame: ${info.size} bytes, keyframe=$keyframe, " +
                "annexB=${isAnnexBPrefix(buffer, info.offset, info.size)}")
        }
        try {
            onFrame.onFrame(encoder, index, buffer, info, keyframe)
        } catch (error: Exception) {
            Log.e(TAG, "frame handler failed", error)
            encoder.releaseOutputBuffer(index, false)
        }
    }

    /** Cheap framing probe: the tunnel needs start codes, so this is logged once. */
    private fun isAnnexBPrefix(buffer: java.nio.ByteBuffer, offset: Int, size: Int): Boolean {
        if (size < 4) return false
        val probe = buffer.duplicate()
        probe.position(offset)
        val first = probe.get()
        val second = probe.get()
        val third = probe.get()
        if (first.toInt() == 0 && second.toInt() == 0 && third.toInt() == 1) return true
        if (size < 5) return false
        val fourth = probe.get()
        return first.toInt() == 0 && second.toInt() == 0 && third.toInt() == 0 &&
            fourth.toInt() == 1
    }

    /**
     * Ends the stream, waits for the encoder to drain what it holds, then tears
     * the codec down. Safe to call when the encoder never started.
     */
    fun stop() {
        val encoder = codec
        if (encoder != null && thread != null) {
            try {
                encoder.signalEndOfInputStream()
            } catch (error: IllegalStateException) {
                Log.w(TAG, "signalEndOfInputStream failed", error)
            }
            val deadline = android.os.SystemClock.elapsedRealtime() + DRAIN_TIMEOUT_MS
            while (!endOfStreamSeen.get() && android.os.SystemClock.elapsedRealtime() < deadline) {
                Thread.sleep(DRAIN_POLL_MS)
            }
            if (!endOfStreamSeen.get()) {
                Log.w(TAG, "encoder did not report end-of-stream within ${DRAIN_TIMEOUT_MS}ms")
            }
        }
        running.set(false)
        thread?.join(STOP_JOIN_MS)
        thread = null
        try {
            encoder?.stop()
        } catch (error: IllegalStateException) {
            Log.w(TAG, "video codec stop failed", error)
        }
        try {
            encoder?.release()
        } catch (error: IllegalStateException) {
            Log.w(TAG, "video codec release failed", error)
        }
        codec = null
        inputSurface?.release()
        inputSurface = null
    }

    private fun MediaFormat.trySetInteger(key: String, value: Int) {
        try {
            setInteger(key, value)
        } catch (error: Exception) {
            Log.d(TAG, "encoder ignores $key=$value")
        }
    }

    private fun MediaFormat.getIntegerOrDefault(key: String, fallback: Int): Int =
        try {
            getInteger(key)
        } catch (error: Exception) {
            fallback
        }

    companion object {
        private const val TAG = "ReSaitreaVideo"
        const val MIME_TYPE = MediaFormat.MIMETYPE_VIDEO_AVC
        private const val DEQUEUE_TIMEOUT_US = 10_000L
        private const val DRAIN_TIMEOUT_MS = 2_000L
        private const val DRAIN_POLL_MS = 10L
        private const val STOP_JOIN_MS = 1_500L
    }
}
