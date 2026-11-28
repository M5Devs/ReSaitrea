// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/**
 * Encoder knobs shared by the UI, the service and the MediaCodec setup.
 *
 * Everything here is validated: MediaCodec throws on odd dimensions or absurd
 * bitrates, and a crash inside the foreground service kills the recording, so
 * the values are clamped once at the edge.
 */
data class EncoderSettings(
    val width: Int = 1920,
    val height: Int = 1080,
    val fps: Int = 60,
    val bitrateKbps: Int = 12_000,
    val keyframeIntervalSec: Int = 2,
    val audioEnabled: Boolean = true,
    val audioBitrateKbps: Int = 128,
    val sampleRate: Int = 48_000,
    val channels: Int = 2,
    val captureInternalAudio: Boolean = false,
    val micGainPercent: Int = 100,
    val internalGainPercent: Int = 100,
) {
    /** Labels describe the short edge, so portrait captures read "1080p" not "1920p". */
    val resolutionLabel: String
        get() {
            val shortEdge = minOf(width, height)
            return when {
                shortEdge >= 2160 -> "4K"
                shortEdge >= 1440 -> "1440p"
                shortEdge >= 1080 -> "1080p"
                shortEdge >= 720 -> "720p"
                shortEdge >= 480 -> "480p"
                else -> "${shortEdge}p"
            } + fps
        }

    val aspectLabel: String get() = "$width × $height"

    /** Even dimensions, sane frame rate, clamped bitrate and keyframe cadence. */
    fun validated(): EncoderSettings {
        val evenWidth = (width / 2 * 2).coerceIn(MIN_DIMENSION, MAX_DIMENSION)
        val evenHeight = (height / 2 * 2).coerceIn(MIN_DIMENSION, MAX_DIMENSION)
        val frameRate = fps.coerceIn(MIN_FPS, MAX_FPS)
        // A high frame rate needs headroom, so the floor scales with it.
        val floor = (evenWidth * evenHeight / 1000).coerceIn(1_000, 8_000)
        return copy(
            width = evenWidth,
            height = evenHeight,
            fps = frameRate,
            bitrateKbps = bitrateKbps.coerceIn(floor, MAX_BITRATE_KBPS),
            keyframeIntervalSec = keyframeIntervalSec.coerceIn(1, 10),
            audioBitrateKbps = audioBitrateKbps.coerceIn(64, 320),
            sampleRate = if (sampleRate == 44_100 || sampleRate == 48_000) {
                sampleRate
            } else {
                48_000
            },
            channels = channels.coerceIn(1, 2),
            micGainPercent = micGainPercent.coerceIn(0, 200),
            internalGainPercent = internalGainPercent.coerceIn(0, 200),
        )
    }

    /** Keyframe period MediaCodec wants: an interval in seconds, not frames. */
    fun keyframeIntervalSeconds(): Int = keyframeIntervalSec.coerceIn(1, 10)

    /** "1080p60" style label for a height/fps pair. */
    companion object {
        const val MIN_DIMENSION = 240
        const val MAX_DIMENSION = 3840
        const val MIN_FPS = 15
        const val MAX_FPS = 120
        const val MAX_BITRATE_KBPS = 60_000

        fun label(height: Int, fps: Int): String =
            EncoderSettings(height = height, fps = fps).resolutionLabel

        /** Standard presets, highest first. */
        fun presets(): List<EncoderSettings> = listOf(
            EncoderSettings(width = 2160, height = 3840, fps = 30, bitrateKbps = 30_000),
            EncoderSettings(width = 1440, height = 2560, fps = 60, bitrateKbps = 20_000),
            EncoderSettings(width = 1080, height = 1920, fps = 60, bitrateKbps = 12_000),
            EncoderSettings(width = 720, height = 1280, fps = 60, bitrateKbps = 6_000),
            EncoderSettings(width = 720, height = 1280, fps = 30, bitrateKbps = 4_000),
        )

        /**
         * Scales a screen capture to at most `maxHeight` while keeping the aspect
         * ratio and even dimensions (encoders reject odd sizes).
         */
        fun scaledToFit(sourceWidth: Int, sourceHeight: Int, maxHeight: Int): Pair<Int, Int> {
            if (sourceWidth <= 0 || sourceHeight <= 0) return 1080 to 1920
            val targetHeight = minOf(sourceHeight, maxHeight)
            val scale = targetHeight.toDouble() / sourceHeight.toDouble()
            val width = (sourceWidth * scale).toInt() / 2 * 2
            val height = targetHeight / 2 * 2
            return width.coerceAtLeast(MIN_DIMENSION) to height.coerceAtLeast(MIN_DIMENSION)
        }

        /** Bitrate LibVpx/MediaCodec tolerate for a resolution, used as a default. */
        fun suggestedBitrateKbps(width: Int, height: Int, fps: Int): Int {
            val pixelsPerSecond = width.toLong() * height.toLong() * fps
            // ~0.1 bit per pixel per frame keeps 1080p60 near 12 Mbit/s.
            val kbps = (pixelsPerSecond * 0.1 / 1000).toInt()
            return kbps.coerceIn(1_000, MAX_BITRATE_KBPS)
        }
    }
}
