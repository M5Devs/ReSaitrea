// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/**
 * PCM helpers for dual-audio capture.
 *
 * Mic and internal audio (`AudioPlaybackCapture`) arrive on two independent
 * `AudioRecord`s with their own clocks and buffer sizes. They are mixed as PCM
 * and encoded once, which keeps a single AAC track in the MP4 - players handle
 * one audio track far better than two - and costs one encoder instead of two.
 */
object AudioMix {
    fun mix(
        mic: ShortArray,
        playback: ShortArray?,
        micGain: Float = 1f,
        playbackGain: Float = 1f,
    ): ShortArray {
        if (playback == null || playback.isEmpty()) {
            return scale(mic, micGain)
        }
        val length = maxOf(mic.size, playback.size)
        val output = ShortArray(length)
        for (index in 0 until length) {
            val a = if (index < mic.size) mic[index] * micGain else 0f
            val b = if (index < playback.size) playback[index] * playbackGain else 0f
            output[index] = saturate(a + b)
        }
        return output
    }

    /** Applies a gain and clips instead of wrapping around. */
    fun scale(samples: ShortArray, gain: Float): ShortArray {
        if (gain == 1f) return samples
        val output = ShortArray(samples.size)
        for (index in samples.indices) {
            output[index] = saturate(samples[index] * gain)
        }
        return output
    }

    fun saturate(value: Float): Short = when {
        value >= Short.MAX_VALUE -> Short.MAX_VALUE
        value <= Short.MIN_VALUE -> Short.MIN_VALUE
        else -> value.toInt().toShort()
    }

    /** Root mean square in the 0..1 range, used to decide "silent" tracks. */
    fun rms(samples: ShortArray): Double {
        if (samples.isEmpty()) return 0.0
        var sum = 0.0
        for (sample in samples) {
            val value = sample.toDouble()
            sum += value * value
        }
        return kotlin.math.sqrt(sum / samples.size) / Short.MAX_VALUE
    }

    fun isSilent(samples: ShortArray, threshold: Double = 0.0005): Boolean =
        rms(samples) < threshold

    /**
     * Linear PCM resampling for interleaved samples. Returns the input when the
     * rates match so the common case stays copy-free.
     */
    fun resample(input: ShortArray, fromRate: Int, toRate: Int, channels: Int): ShortArray {
        if (fromRate == toRate || input.isEmpty() || channels <= 0) return input
        val frames = input.size / channels
        if (frames == 0) return input
        val ratio = toRate.toDouble() / fromRate.toDouble()
        val outputFrames = (frames * ratio).toInt().coerceAtLeast(1)
        val output = ShortArray(outputFrames * channels)
        for (frame in 0 until outputFrames) {
            val sourcePosition = frame / ratio
            val left = sourcePosition.toInt().coerceAtMost(frames - 1)
            val right = (left + 1).coerceAtMost(frames - 1)
            val fraction = (sourcePosition - left).toFloat()
            for (channel in 0 until channels) {
                val a = input[left * channels + channel].toFloat()
                val b = input[right * channels + channel].toFloat()
                output[frame * channels + channel] = saturate(a + (b - a) * fraction)
            }
        }
        return output
    }
}

/**
 * Detection and conversion of H.264 NAL framing.
 *
 * MediaCodec encoders disagree: most emit Annex-B (start-code prefixed) NAL
 * units, some emit AVCC (4-byte length prefixed) even though MediaMuxer accepts
 * both. The tunnel needs Annex-B because the relay forwards the byte stream
 * untouched, so the framing is checked once per buffer and converted when
 * needed.
 */
object NalFormatting {
    fun isAnnexB(data: ByteArray, offset: Int = 0, size: Int = data.size - offset): Boolean {
        if (size < 4) return false
        return (data[offset] == 0.toByte() && data[offset + 1] == 0.toByte() &&
            data[offset + 2] == 1.toByte()) ||
            (size >= 5 && data[offset] == 0.toByte() && data[offset + 1] == 0.toByte() &&
                data[offset + 2] == 0.toByte() && data[offset + 3] == 1.toByte())
    }

    /** Converts an AVCC buffer (4-byte length prefixes) to Annex-B. */
    fun avccToAnnexB(data: ByteArray, lengthSize: Int = 4): ByteArray {
        require(lengthSize in 1..4) { "lengthSize must be 1..4" }
        val output = ArrayList<Byte>(data.size + 16)
        var position = 0
        while (position + lengthSize <= data.size) {
            var length = 0L
            for (index in 0 until lengthSize) {
                length = (length shl 8) or (data[position + index].toLong() and 0xFF)
            }
            position += lengthSize
            if (length <= 0L || position + length > data.size) break
            output.add(0)
            output.add(0)
            output.add(0)
            output.add(1)
            for (index in 0 until length.toInt()) {
                output.add(data[position + index])
            }
            position += length.toInt()
        }
        return output.toByteArray()
    }

    /** NAL unit types in an Annex-B buffer (5 = IDR slice, 7 = SPS, 8 = PPS). */
    fun nalUnitTypes(data: ByteArray): List<Int> {
        val types = ArrayList<Int>()
        var index = 0
        while (index + 3 < data.size) {
            val startLength = when {
                data[index] == 0.toByte() && data[index + 1] == 0.toByte() &&
                    data[index + 2] == 1.toByte() -> 3
                index + 4 < data.size && data[index] == 0.toByte() &&
                    data[index + 1] == 0.toByte() && data[index + 2] == 0.toByte() &&
                    data[index + 3] == 1.toByte() -> 4
                else -> {
                    index++
                    continue
                }
            }
            val headerIndex = index + startLength
            if (headerIndex < data.size) {
                types.add(data[headerIndex].toInt() and 0x1F)
            }
            index = headerIndex
        }
        return types
    }

    fun containsKeyFrame(data: ByteArray): Boolean {
        val types = nalUnitTypes(data)
        return types.contains(5) || types.contains(7)
    }

    /**
     * AVCDecoderConfigurationRecord from the SPS/PPS pairs the encoder hands out
     * in `csd-0`/`csd-1`. The relay forwards it to players that join mid-stream.
     */
    fun codecConfigRecord(sps: ByteArray, pps: ByteArray): ByteArray {
        val record = ArrayList<Byte>(sps.size + pps.size + 16)
        record.add(1)
        record.add(sps.getOrElse(1) { 0.toByte() })
        record.add(sps.getOrElse(2) { 0.toByte() })
        record.add(sps.getOrElse(3) { 0.toByte() })
        record.add(0xFF.toByte())
        record.add(0xE1.toByte())
        record.add((sps.size shr 8).toByte())
        record.add((sps.size and 0xFF).toByte())
        sps.forEach { record.add(it) }
        record.add(1)
        record.add((pps.size shr 8).toByte())
        record.add((pps.size and 0xFF).toByte())
        pps.forEach { record.add(it) }
        return record.toByteArray()
    }
}

/** 3-2-1 countdown used before every take. */
class CountdownState(private val startSeconds: Int = 3) {
    var remaining: Int = startSeconds
        private set
    private var cancelled = false

    val isFinished: Boolean get() = cancelled || remaining <= 0

    /** Advances one second; returns the number to display, or null when done. */
    fun tick(): Int? {
        if (cancelled) return null
        remaining -= 1
        if (remaining <= 0) {
            remaining = 0
            return null
        }
        return remaining
    }

    fun cancel() {
        cancelled = true
        remaining = 0
    }
}

/** Placement maths for the floating pill and the facecam bubble. */
data class OverlayGeometry(val screenWidth: Int, val screenHeight: Int) {
    fun clampTopLeft(x: Float, y: Float, width: Int, height: Int): Pair<Float, Float> {
        val maxX = (screenWidth - width).coerceAtLeast(0).toFloat()
        val maxY = (screenHeight - height).coerceAtLeast(0).toFloat()
        return x.coerceIn(0f, maxX) to y.coerceIn(0f, maxY)
    }

    /** Facecam edge length for a percentage of the short screen edge. */
    fun facecamSize(percent: Float): Int {
        val shortEdge = minOf(screenWidth, screenHeight)
        val raw = (shortEdge * (percent / 100f)).toInt()
        return raw.coerceIn(96, shortEdge / 2)
    }

    /** Snap a drag to the nearest horizontal edge, keeping a margin. */
    fun snapToEdge(x: Float, y: Float, width: Int, height: Int, margin: Int = 16): Pair<Float, Float> {
        val centre = screenWidth / 2f
        val targetX = if (x + width / 2f < centre) margin.toFloat()
        else (screenWidth - width - margin).toFloat()
        return clampTopLeft(targetX, y, width, height)
    }
}
