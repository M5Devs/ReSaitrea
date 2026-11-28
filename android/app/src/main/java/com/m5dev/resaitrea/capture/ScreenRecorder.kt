// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.Context
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.SystemClock
import android.util.Log
import com.m5dev.resaitrea.core.EncoderSettings
import com.m5dev.resaitrea.core.PresentationClock
import com.m5dev.resaitrea.core.muxer.Mp4Recorder
import com.m5dev.resaitrea.live.CodecBufferReleaser
import com.m5dev.resaitrea.live.LiveStreamController
import com.m5dev.resaitrea.live.RelayStats
import java.io.File
import java.util.concurrent.atomic.AtomicLong

/** What one finished take produced. */
data class RecordingResult(
    val file: File?,
    val uri: android.net.Uri?,
    val durationMs: Long,
    val sizeBytes: Long,
    val frames: Long,
    val displayName: String,
    val error: String? = null,
) {
    val ok: Boolean get() = uri != null && error == null
}

data class RecordingStats(
    val elapsedMs: Long,
    val frames: Long,
    val bytes: Long,
    val paused: Boolean,
    val relay: RelayStats,
    val internalAudio: Boolean,
)

/**
 * One screen recording: `VirtualDisplay` -> H.264 surface encoder -> MediaMuxer,
 * with the same frames published into the `PacketHub` for live mode.
 *
 * Pause does not tear anything down. The encoders are suspended, the pause span
 * is recorded, and every timestamp written to the muxer and to the tunnel is
 * shifted by `PresentationClock`, so the file has no dead gap.
 *
 * Stopping is ordered: both encoders drain their end-of-stream buffers first,
 * then [Mp4Recorder.finish] stops and releases the muxer, and only then does the
 * [RecordingTarget] close its descriptor / clear `IS_PENDING`. Closing the
 * destination any earlier is what produces an MP4 with no `moov`.
 */
class ScreenRecorder(
    private val context: Context,
    private val settings: EncoderSettings,
    private val projection: MediaProjection,
    private val live: LiveStreamController,
    private val displayName: String,
    private val target: RecordingTarget,
) {
    private val clock = PresentationClock()
    private val startedAtMs = SystemClock.elapsedRealtime()
    private val pausedMs = AtomicLong()
    private var pauseStartMs = 0L

    private var muxer: Mp4Recorder? = null
    private var video: VideoEncoder? = null
    private var audio: AudioCapture? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var paused = false
    private var videoTrack = -1
    private var audioTrack = -1

    val isPaused: Boolean get() = paused
    val file: File? get() = target.workingFile

    fun start(): Boolean {
        beginMuxer()?.let { } ?: return false

        val videoEncoder = VideoEncoder(
            settings = settings,
            onFormat = { format -> handleVideoFormat(format) },
            onFrame = { codec, index, buffer, info, keyframe ->
                handleVideoFrame(codec, index, buffer, info, keyframe)
            },
        )
        video = videoEncoder

        val surface = try {
            videoEncoder.prepare()
        } catch (error: Exception) {
            Log.e(TAG, "cannot prepare the video encoder", error)
            teardown()
            return false
        }

        val density = context.resources.displayMetrics.densityDpi
        virtualDisplay = projection.createVirtualDisplay(
            "ReSaitreaCapture",
            videoEncoder.configuredWidth,
            videoEncoder.configuredHeight,
            density,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR or
                DisplayManager.VIRTUAL_DISPLAY_FLAG_PUBLIC,
            surface,
            null,
            null,
        )
        if (virtualDisplay == null) {
            Log.e(TAG, "createVirtualDisplay returned null")
            teardown()
            return false
        }

        clock.start(nowUs())
        videoEncoder.start()

        if (settings.audioEnabled) {
            val capture = AudioCapture(
                settings = settings,
                projection = projection,
                baseUs = nowUs(),
                toOutputTime = clock::toOutputTime,
                onFormat = { format -> handleAudioFormat(format) },
                onEncoded = { buffer, info -> handleAudioFrame(buffer, info) },
            )
            audio = capture
            if (capture.prepare(context)) {
                capture.start()
            } else {
                // No audio at all: let the muxer start with video only.
                muxer?.skipAudio()
                audio = null
                requestKeyFrameIfMuxerJustStarted()
            }
        } else {
            muxer?.skipAudio()
        }

        Log.i(TAG, "recording ${videoEncoder.configuredWidth}x" +
            "${videoEncoder.configuredHeight}@${settings.fps} -> $displayName")
        return true
    }

    /** Creates the muxer and the recorder that enforces its start/stop rules. */
    private fun beginMuxer(): Mp4Recorder? {
        if (muxer != null) return muxer
        val backend = try {
            target.openBackend()
        } catch (error: Exception) {
            Log.e(TAG, "cannot open ${displayName} for writing", error)
            return null
        }
        return Mp4Recorder(backend, expectAudio = settings.audioEnabled).also { muxer = it }
    }

    fun pause() {
        if (paused) return
        paused = true
        pauseStartMs = SystemClock.elapsedRealtime()
        clock.pause(nowUs())
        video?.setSuspended(true)
    }

    fun resume() {
        if (!paused) return
        paused = false
        pausedMs.addAndGet(SystemClock.elapsedRealtime() - pauseStartMs)
        clock.resume(nowUs())
        video?.setSuspended(false)
        video?.requestKeyFrame()
    }

    /**
     * Drains both encoders, finalises the muxer and the destination, and
     * reports what happened. The muxer is stopped even when a write failed,
     * because that is what writes the `moov` atom.
     */
    fun stop(): RecordingResult {
        val elapsed = SystemClock.elapsedRealtime() - startedAtMs
        video?.setSuspended(false)
        virtualDisplay?.release()
        virtualDisplay = null
        video?.stop()
        video = null
        audio?.stop()
        audio = null

        val recorder = muxer
        muxer = null
        val result = recorder?.finish()
        val uri = target.complete(result ?: noMuxerResult())
        if (result != null && !result.ok) {
            Log.w(TAG, "muxer reported: ${result.error}; kept ${target.workingFile?.name ?: displayName}")
        }

        Log.i(TAG, "finished: $displayName, ${result?.bytes ?: 0L} bytes, " +
            "${result?.samples ?: 0L} samples, clamped=${result?.clampedTimestamps ?: 0L}, " +
            "relay=${live.statsSummary()}")
        return RecordingResult(
            file = if (uri != null) null else target.workingFile,
            uri = uri,
            durationMs = (elapsed - pausedMs.get()).coerceAtLeast(0L),
            sizeBytes = result?.bytes ?: 0L,
            frames = result?.samples ?: 0L,
            displayName = displayName,
            error = when {
                result == null -> "no muxer"
                uri == null -> result.error ?: "the recording could not be saved"
                else -> null
            },
        )
    }

    fun stats(): RecordingStats {
        val elapsed = SystemClock.elapsedRealtime() - startedAtMs - pausedMs.get()
        return RecordingStats(
            elapsedMs = if (paused) pauseStartMs - startedAtMs - pausedMs.get() else elapsed,
            frames = muxer?.sampleCount ?: 0L,
            bytes = muxer?.byteCount ?: 0L,
            paused = paused,
            relay = live.relayStats(),
            internalAudio = audio?.internalAudioActive ?: false,
        )
    }

    private fun handleVideoFormat(format: MediaFormat) {
        val trackFormat = format.toTrackFormat(settings.fps) ?: return
        val track = muxer?.addVideoTrack(trackFormat) ?: return
        videoTrack = track
        if (track < 0) {
            Log.e(TAG, "video track rejected: ${muxer?.lastError}")
        }
    }

    private fun handleAudioFormat(format: MediaFormat) {
        val trackFormat = format.toTrackFormat() ?: return
        val track = muxer?.addAudioTrack(trackFormat) ?: return
        audioTrack = track
        if (track < 0) {
            Log.e(TAG, "audio track rejected: ${muxer?.lastError}")
            return
        }
        requestKeyFrameIfMuxerJustStarted()
    }

    /**
     * Frames that arrive before every track is known cannot be muxed, so the
     * take starts on the first *kept* frame - which must be an IDR or the first
     * seconds decode into artifacts.
     */
    private fun requestKeyFrameIfMuxerJustStarted() {
        if (muxer?.isStarted == true && muxer?.sampleCount == 0L) {
            video?.requestKeyFrame()
        }
    }

    private fun handleVideoFrame(
        codec: MediaCodec,
        codecIndex: Int,
        buffer: java.nio.ByteBuffer,
        info: MediaCodec.BufferInfo,
        keyframe: Boolean,
    ) {
        val adjusted = shiftedInfo(info)
        muxer?.write(
            buffer = buffer,
            offset = adjusted.offset,
            size = adjusted.size,
            ptsUs = adjusted.presentationTimeUs,
            flags = info.flags.toSampleFlags(),
            isVideo = true,
        )

        // Hand the buffer to the core without copying it. The hub keeps the
        // pointer valid and returns the buffer to the codec when the last sink
        // is done, so only release it here when nothing took ownership.
        val published = live.publish(
            source = buffer,
            offset = info.offset,
            size = info.size,
            streamIndex = 0,
            ptsUs = adjusted.presentationTimeUs,
            dtsUs = adjusted.presentationTimeUs,
            keyframe = keyframe,
            bframe = false,
            video = true,
            releaser = CodecBufferReleaser { codec.releaseOutputBuffer(codecIndex, false) },
        )
        if (!published) {
            codec.releaseOutputBuffer(codecIndex, false)
        }
    }

    private fun handleAudioFrame(
        buffer: java.nio.ByteBuffer,
        info: MediaCodec.BufferInfo,
    ) {
        val adjusted = shiftedInfo(info)
        muxer?.write(
            buffer = buffer,
            offset = adjusted.offset,
            size = adjusted.size,
            ptsUs = adjusted.presentationTimeUs,
            flags = info.flags.toSampleFlags(),
            isVideo = false,
        )

        // Audio frames are ~1 KiB and the codec recycles them immediately, so
        // they are copied into the hub instead of borrowed.
        val copy = ByteArray(info.size)
        val duplicate = buffer.duplicate()
        duplicate.position(info.offset)
        duplicate.get(copy)
        live.publishCopy(
            payload = copy,
            streamIndex = 1,
            ptsUs = adjusted.presentationTimeUs,
            keyframe = true,
            video = false,
        )
    }

    /** Rewrites the encoder timestamp onto the pause-compensated timeline. */
    private fun shiftedInfo(info: MediaCodec.BufferInfo): MediaCodec.BufferInfo {
        val copy = MediaCodec.BufferInfo()
        copy.set(info.offset, info.size, clock.toOutputTime(info.presentationTimeUs), info.flags)
        return copy
    }

    private fun nowUs(): Long = SystemClock.elapsedRealtimeNanos() / 1000

    private fun noMuxerResult() = Mp4Recorder.Result(
        started = false,
        stopped = false,
        samples = 0L,
        bytes = 0L,
        clampedTimestamps = 0L,
        droppedSamples = 0L,
        error = "the muxer never started",
    )

    private fun teardown() {
        video?.stop()
        video = null
        audio?.stop()
        audio = null
        virtualDisplay?.release()
        virtualDisplay = null
        muxer?.finish()
        muxer = null
        target.discard()
    }

    companion object {
        private const val TAG = "ReSaitreaRecorder"
    }
}
