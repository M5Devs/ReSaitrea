// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.annotation.SuppressLint
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioPlaybackCaptureConfiguration
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.Build
import android.util.Log
import com.m5dev.resaitrea.core.AudioMix
import com.m5dev.resaitrea.core.EncoderSettings
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Dual-audio capture: microphone plus, when the OS allows it, the audio the
 * device is playing (`AudioPlaybackCapture`, API 29+).
 *
 * Both sources are read on one thread, mixed as PCM with per-source gain and
 * encoded once into AAC-LC. A single audio track keeps the MP4 playable
 * everywhere and avoids running two AAC encoders for the same timeline.
 *
 * [stop] queues an end-of-stream input buffer and lets the encoder emit its last
 * frames before the codec is stopped, so the audio track does not end short of
 * the video track.
 */
class AudioCapture(
    private val settings: EncoderSettings,
    private val projection: MediaProjection?,
    /** Origin of the synthetic audio counter on the monotonic clock. */
    private val baseUs: Long,
    /** Maps a capture timestamp onto the pause-compensated timeline. */
    private val toOutputTime: (Long) -> Long,
    private val onFormat: (MediaFormat) -> Unit,
    private val onEncoded: (java.nio.ByteBuffer, MediaCodec.BufferInfo) -> Unit,
) {
    private var encoder: MediaCodec? = null
    private var mic: AudioRecord? = null
    private var playback: AudioRecord? = null
    private var thread: Thread? = null
    private val running = AtomicBoolean(false)
    private val endOfStreamSeen = AtomicBoolean(false)
    private var capturedPtsUs = 0L

    var internalAudioActive = false
        private set

    /** Opens the mic (and playback capture when possible). Returns false if no audio at all. */
    @SuppressLint("MissingPermission")
    fun prepare(context: android.content.Context): Boolean {
        val sampleRate = settings.sampleRate
        val format = AudioFormat.Builder()
            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setSampleRate(sampleRate)
            .setChannelMask(if (settings.channels == 1) AudioFormat.CHANNEL_IN_MONO
            else AudioFormat.CHANNEL_IN_STEREO)
            .build()

        val frameBytes = if (settings.channels == 1) 2 else 4
        val minBuffer = AudioRecord.getMinBufferSize(
            sampleRate,
            if (settings.channels == 1) AudioFormat.CHANNEL_IN_MONO else AudioFormat.CHANNEL_IN_STEREO,
            AudioFormat.ENCODING_PCM_16BIT,
        ).coerceAtLeast(sampleRate / 2 * frameBytes)

        mic = try {
            AudioRecord.Builder()
                .setAudioSource(android.media.MediaRecorder.AudioSource.VOICE_RECOGNITION)
                .setAudioFormat(format)
                .setBufferSizeInBytes(minBuffer * 2)
                .build()
                .takeIf { it.state == AudioRecord.STATE_INITIALIZED }
        } catch (error: Exception) {
            Log.e(TAG, "microphone unavailable", error)
            null
        }

        if (settings.captureInternalAudio && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q &&
            projection != null
        ) {
            playback = try {
                val config = AudioPlaybackCaptureConfiguration.Builder(projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                    .build()
                AudioRecord.Builder()
                    .setAudioPlaybackCaptureConfig(config)
                    .setAudioFormat(format)
                    .setBufferSizeInBytes(minBuffer * 2)
                    .build()
                    .takeIf { it.state == AudioRecord.STATE_INITIALIZED }
            } catch (error: Exception) {
                Log.w(TAG, "internal audio capture unavailable", error)
                null
            }
        }
        internalAudioActive = playback != null

        val microphone = mic
        if (microphone == null && playback == null) {
            Log.w(TAG, "no audio source; recording video only")
            return false
        }

        encoder = try {
            val mediaFormat = MediaFormat.createAudioFormat(
                MediaFormat.MIMETYPE_AUDIO_AAC,
                sampleRate,
                settings.channels,
            ).apply {
                setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
                setInteger(MediaFormat.KEY_BIT_RATE, settings.audioBitrateKbps * 1000)
                setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16 * 1024)
                trySetInteger(MediaFormat.KEY_PRIORITY, 0)
            }
            MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC).apply {
                configure(mediaFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
        } catch (error: Exception) {
            Log.e(TAG, "cannot create the AAC encoder", error)
            releaseSources()
            null
        }
        return encoder != null
    }

    fun start() {
        val codec = encoder ?: return
        codec.start()
        mic?.startRecording()
        playback?.startRecording()
        running.set(true)
        thread = Thread({ pump(codec) }, "rs-audio-pump").apply { start() }
    }

    private fun pump(codec: MediaCodec) {
        val frameBytes = if (settings.channels == 1) 2 else 4
        val bufferSize = settings.sampleRate / 50 * frameBytes // 20 ms
        val micBuffer = ShortArray(bufferSize / 2)
        val playbackBuffer = ShortArray(bufferSize / 2)
        val micGain = settings.micGainPercent / 100f
        val playbackGain = settings.internalGainPercent / 100f
        val info = MediaCodec.BufferInfo()

        while (running.get()) {
            val micRead = mic?.let { record -> read(record, micBuffer) } ?: 0
            val playbackRead = playback?.let { record -> read(record, playbackBuffer) } ?: 0
            if (micRead <= 0 && playbackRead <= 0) {
                continue
            }
            val micChunk = if (micRead > 0) micBuffer.copyOf(micRead) else ShortArray(0)
            val playbackChunk = if (playbackRead > 0) playbackBuffer.copyOf(playbackRead) else ShortArray(0)
            val mixed = AudioMix.mix(micChunk, playbackChunk, micGain, playbackGain)
            queue(codec, mixed)
            drain(codec, info)
        }

        // Flush what the encoder still holds so the audio track matches the video.
        val inputIndex = codec.dequeueInputBuffer(EOS_TIMEOUT_US)
        if (inputIndex >= 0) {
            codec.queueInputBuffer(
                inputIndex,
                0,
                0,
                toOutputTime(baseUs + capturedPtsUs),
                MediaCodec.BUFFER_FLAG_END_OF_STREAM,
            )
        }
        val deadline = android.os.SystemClock.elapsedRealtime() + DRAIN_TIMEOUT_MS
        while (!endOfStreamSeen.get() && android.os.SystemClock.elapsedRealtime() < deadline) {
            drain(codec, info)
        }
        Log.i(TAG, "audio pump finished (eos=${endOfStreamSeen.get()})")
    }

    private fun read(record: AudioRecord, target: ShortArray): Int {
        val count = record.read(target, 0, target.size)
        return count.coerceAtLeast(0)
    }

    private fun queue(codec: MediaCodec, samples: ShortArray) {
        if (samples.isEmpty()) return
        val inputIndex = codec.dequeueInputBuffer(DEQUEUE_TIMEOUT_US)
        if (inputIndex < 0) return
        val input = codec.getInputBuffer(inputIndex) ?: return
        input.clear()
        input.order(java.nio.ByteOrder.LITTLE_ENDIAN)
        input.asShortBuffer().put(samples)
        val bytes = samples.size * 2
        // The counter is wall-clock based so a pause is compensated exactly like
        // the video track; without this the audio drifts behind after a pause.
        codec.queueInputBuffer(inputIndex, 0, bytes, toOutputTime(baseUs + capturedPtsUs), 0)
        capturedPtsUs += samples.size.toLong() * 1_000_000L /
            (settings.sampleRate.toLong() * settings.channels)
    }

    private fun drain(codec: MediaCodec, info: MediaCodec.BufferInfo) {
        while (true) {
            val outputIndex = codec.dequeueOutputBuffer(info, 0)
            when {
                outputIndex == MediaCodec.INFO_TRY_AGAIN_LATER -> return
                outputIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> onFormat(codec.outputFormat)
                outputIndex >= 0 -> {
                    val endOfStream = info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0
                    val buffer = codec.getOutputBuffer(outputIndex)
                    if (buffer != null && info.size > 0 &&
                        info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0
                    ) {
                        buffer.position(info.offset)
                        buffer.limit(info.offset + info.size)
                        onEncoded(buffer, info)
                    }
                    codec.releaseOutputBuffer(outputIndex, false)
                    if (endOfStream) {
                        endOfStreamSeen.set(true)
                        return
                    }
                }
            }
        }
    }

    fun stop() {
        running.set(false)
        thread?.join(STOP_JOIN_MS)
        thread = null
        try {
            mic?.stop()
        } catch (error: IllegalStateException) {
            Log.d(TAG, "mic stop: ${error.message}")
        }
        try {
            playback?.stop()
        } catch (error: IllegalStateException) {
            Log.d(TAG, "playback stop: ${error.message}")
        }
        releaseSources()
        try {
            encoder?.stop()
        } catch (error: IllegalStateException) {
            Log.d(TAG, "audio codec stop: ${error.message}")
        }
        try {
            encoder?.release()
        } catch (error: IllegalStateException) {
            Log.d(TAG, "audio codec release: ${error.message}")
        }
        encoder = null
    }

    private fun releaseSources() {
        mic?.release()
        mic = null
        playback?.release()
        playback = null
    }

    private fun MediaFormat.trySetInteger(key: String, value: Int) {
        try {
            setInteger(key, value)
        } catch (error: Exception) {
            Log.d(TAG, "audio encoder ignores $key=$value")
        }
    }

    companion object {
        private const val TAG = "ReSaitreaAudio"
        private const val DEQUEUE_TIMEOUT_US = 10_000L
        private const val EOS_TIMEOUT_US = 100_000L
        private const val DRAIN_TIMEOUT_MS = 1_500L
        private const val STOP_JOIN_MS = 2_000L
    }
}
