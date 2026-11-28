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
)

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
 */
class ScreenRecorder(
    private val context: Context,
    private val settings: EncoderSettings,
    private val projection: MediaProjection,
    private val live: LiveStreamController,
    private val displayName: String,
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
    private var outputFile: File? = null

    val isPaused: Boolean get() = paused
    val file: File? get() = outputFile

    fun start(): Boolean {
        val directory = File(context.cacheDir, "recordings").apply { mkdirs() }
        val file = File(directory, "capture-${System.currentTimeMillis()}.mp4")
        outputFile = file

        val recorder = Mp4Recorder(file, expectAudio = settings.audioEnabled)
        muxer = recorder

        val videoEncoder = VideoEncoder(
            settings = settings,
            onFormat = { format -> handleVideoFormat(recorder, format) },
            onFrame = { codec, index, buffer, info, keyframe ->
                handleVideoFrame(recorder, codec, index, buffer, info, keyframe)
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
                onFormat = { format -> handleAudioFormat(recorder, format) },
                onEncoded = { buffer, info -> handleAudioFrame(recorder, buffer, info) },
            )
            audio = capture
            if (capture.prepare(context)) {
                capture.start()
            } else {
                // No audio at all: let the muxer start with video only.
                recorder.skipAudio()
                audio = null
            }
        } else {
            recorder.skipAudio()
        }

        Log.i(TAG, "recording ${videoEncoder.configuredWidth}x" +
            "${videoEncoder.configuredHeight}@${settings.fps} " +
            "-> ${file.absolutePath}")
        return true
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

    /** Stops everything, finalises the file and publishes it to the gallery. */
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
        val frames = recorder?.frames ?: 0L
        val wroteFile = recorder?.stop() ?: 0L
        muxer = null

        val file = outputFile
        val uri = if (file != null && wroteFile > 0L) {
            MediaStoreExport.publish(context, file, displayName)
        } else {
            file?.delete()
            null
        }
        Log.i(TAG, "finished: $displayName, ${wroteFile / 1024} KiB, $frames frames, " +
            "relay=${live.statsSummary()}")
        return RecordingResult(
            file = if (uri != null) null else file,
            uri = uri,
            durationMs = (elapsed - pausedMs.get()).coerceAtLeast(0L),
            sizeBytes = wroteFile,
            frames = frames,
            displayName = displayName,
        )
    }

    fun stats(): RecordingStats {
        val elapsed = SystemClock.elapsedRealtime() - startedAtMs - pausedMs.get()
        return RecordingStats(
            elapsedMs = if (paused) pauseStartMs - startedAtMs - pausedMs.get() else elapsed,
            frames = muxer?.frames ?: 0L,
            bytes = muxer?.bytes ?: 0L,
            paused = paused,
            relay = live.relayStats(),
            internalAudio = audio?.internalAudioActive ?: false,
        )
    }

    private fun handleVideoFormat(recorder: Mp4Recorder, format: MediaFormat) {
        recorder.addVideoTrack(format)
        videoTrack = recorder.videoTrackIndex
    }

    private fun handleAudioFormat(recorder: Mp4Recorder, format: MediaFormat) {
        recorder.addAudioTrack(format)
        audioTrack = recorder.audioTrackIndex
    }

    private fun handleVideoFrame(
        recorder: Mp4Recorder,
        codec: MediaCodec,
        codecIndex: Int,
        buffer: java.nio.ByteBuffer,
        info: MediaCodec.BufferInfo,
        keyframe: Boolean,
    ) {
        val adjusted = shiftedInfo(info)
        val track = bufferIndex(recorder, isVideo = true)
        recorder.write(track, buffer, adjusted)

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
        recorder: Mp4Recorder,
        buffer: java.nio.ByteBuffer,
        info: MediaCodec.BufferInfo,
    ) {
        val track = bufferIndex(recorder, isVideo = false)
        val adjusted = shiftedInfo(info)
        recorder.write(track, buffer, adjusted)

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

    private fun bufferIndex(recorder: Mp4Recorder, isVideo: Boolean): Int =
        if (isVideo) {
            if (videoTrack < 0) recorder.videoTrackIndex else videoTrack
        } else {
            if (audioTrack < 0) recorder.audioTrackIndex else audioTrack
        }

    /** Rewrites the encoder timestamp onto the pause-compensated timeline. */
    private fun shiftedInfo(info: MediaCodec.BufferInfo): MediaCodec.BufferInfo {
        val copy = MediaCodec.BufferInfo()
        copy.set(info.offset, info.size, clock.toOutputTime(info.presentationTimeUs), info.flags)
        return copy
    }

    private fun nowUs(): Long = SystemClock.elapsedRealtimeNanos() / 1000

    private fun teardown() {
        video?.stop()
        video = null
        audio?.stop()
        audio = null
        virtualDisplay?.release()
        virtualDisplay = null
        muxer?.stop()
        muxer = null
        outputFile?.delete()
        outputFile = null
    }

    companion object {
        private const val TAG = "ReSaitreaRecorder"
    }
}
