// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.time.ZoneId

class EncoderSettingsTest {

    @Test
    fun oddDimensionsBecomeEven() {
        val validated = EncoderSettings(width = 1081, height = 1921).validated()
        assertEquals(1080, validated.width)
        assertEquals(1920, validated.height)
    }

    @Test
    fun dimensionsAreClampedToTheSupportedRange() {
        val tiny = EncoderSettings(width = 32, height = 30).validated()
        assertEquals(EncoderSettings.MIN_DIMENSION, tiny.width)
        assertEquals(EncoderSettings.MIN_DIMENSION, tiny.height)

        val huge = EncoderSettings(width = 9000, height = 9000).validated()
        assertEquals(EncoderSettings.MAX_DIMENSION, huge.width)
        assertEquals(EncoderSettings.MAX_DIMENSION, huge.height)
    }

    @Test
    fun frameRateIsClamped() {
        assertEquals(EncoderSettings.MIN_FPS, EncoderSettings(fps = 1).validated().fps)
        assertEquals(EncoderSettings.MAX_FPS, EncoderSettings(fps = 480).validated().fps)
        assertEquals(60, EncoderSettings(fps = 60).validated().fps)
    }

    @Test
    fun bitrateFloorScalesWithResolution() {
        val low = EncoderSettings(width = 1080, height = 1920, fps = 60, bitrateKbps = 100).validated()
        assertTrue("floor for 1080x1920 should be above 2 Mbit/s", low.bitrateKbps >= 2_000)

        val high = EncoderSettings(bitrateKbps = 999_999).validated()
        assertEquals(EncoderSettings.MAX_BITRATE_KBPS, high.bitrateKbps)
    }

    @Test
    fun audioSettingsAreNormalised() {
        val validated = EncoderSettings(
            sampleRate = 22_050,
            channels = 7,
            audioBitrateKbps = 10,
            micGainPercent = -5,
            internalGainPercent = 900,
        ).validated()
        assertEquals(48_000, validated.sampleRate)
        assertEquals(2, validated.channels)
        assertEquals(64, validated.audioBitrateKbps)
        assertEquals(0, validated.micGainPercent)
        assertEquals(200, validated.internalGainPercent)
    }

    @Test
    fun supportedSampleRatesSurviveValidation() {
        assertEquals(44_100, EncoderSettings(sampleRate = 44_100).validated().sampleRate)
        assertEquals(48_000, EncoderSettings(sampleRate = 48_000).validated().sampleRate)
    }

    @Test
    fun keyframeIntervalStaysInTheCodecFriendlyWindow() {
        assertEquals(1, EncoderSettings(keyframeIntervalSec = 0).validated().keyframeIntervalSec)
        assertEquals(10, EncoderSettings(keyframeIntervalSec = 60).validated().keyframeIntervalSec)
    }

    @Test
    fun labelsDescribeTheOutput() {
        assertEquals("1080p60", EncoderSettings(width = 1080, height = 1920, fps = 60).resolutionLabel)
        assertEquals("720p30", EncoderSettings(width = 720, height = 1280, fps = 30).resolutionLabel)
        assertEquals("4K30", EncoderSettings(width = 2160, height = 3840, fps = 30).resolutionLabel)
        assertEquals("1920 × 1080", EncoderSettings().aspectLabel)
    }

    @Test
    fun scalingKeepsAspectRatioAndEvenSizes() {
        val (width, height) = EncoderSettings.scaledToFit(1080, 2400, 1920)
        assertEquals(1920, height)
        assertEquals(864, width)
        assertTrue(width % 2 == 0 && height % 2 == 0)
    }

    @Test
    fun scalingNeverUpscales() {
        val (width, height) = EncoderSettings.scaledToFit(720, 1280, 1920)
        assertEquals(720, width)
        assertEquals(1280, height)
    }

    @Test
    fun presetsAreOrderedAndValid() {
        val presets = EncoderSettings.presets()
        assertTrue(presets.size >= 3)
        val validated = presets.map { it.validated() }
        assertEquals(presets.size, validated.count { it.height >= 480 })
        assertFalse(validated.any { it.width % 2 != 0 || it.height % 2 != 0 })
    }

    @Test
    fun suggestedBitrateIsReasonableForKnownSizes() {
        val hd = EncoderSettings.suggestedBitrateKbps(1920, 1080, 60)
        assertTrue("1080p60 suggested $hd", hd in 6_000..20_000)
        val sd = EncoderSettings.suggestedBitrateKbps(1280, 720, 30)
        assertTrue("720p30 suggested $sd", sd in 1_000..5_000)
    }
}

class RecordingNamingTest {

    private val zone = ZoneId.of("UTC")
    private val epoch = 1_767_238_400_000L // 2026-01-01T03:33:20Z

    @Test
    fun timestampIsStableForAFixedInstant() {
        assertEquals("20260101_033320", RecordingNaming.timestamp(epoch, zone))
    }

    @Test
    fun displayNameFollowsTheAlbumConvention() {
        assertEquals("ReSaitrea_20260101_033320.mp4", RecordingNaming.displayName(epoch, zone = zone))
        assertEquals(
            "ReSaitrea_20260101_033320-2.mp4",
            RecordingNaming.displayName(epoch, index = 2, zone = zone),
        )
    }

    @Test
    fun customPrefixesAreSanitised() {
        assertEquals("my_clip", RecordingNaming.sanitizePrefix("my clip"))
        assertEquals("Trip_2026", RecordingNaming.sanitizePrefix("Trip/2026"))
        assertEquals(
            "Trip_2026_20260101_033320.mp4",
            RecordingNaming.displayName(epoch, prefix = "Trip 2026", zone = zone),
        )
        assertEquals("ReSaitrea", RecordingNaming.sanitizePrefix("   "))
        assertEquals("a-b_c", RecordingNaming.sanitizePrefix("a-b_c"))
    }

    @Test
    fun uniqueNameAddsACounterOnlyWhenNeeded() {
        val taken = setOf("clip.mp4", "clip-2.mp4")
        assertEquals("clip.mp4", RecordingNaming.uniqueName("clip.mp4") { false })
        assertEquals("clip-3.mp4", RecordingNaming.uniqueName("clip.mp4") { it in taken })
    }

    @Test
    fun uniqueNameHandlesNamesWithoutAnExtension() {
        assertEquals("clip-2", RecordingNaming.uniqueName("clip") { it == "clip" })
    }

    @Test
    fun albumPathMatchesTheExportCode() {
        assertEquals("DCIM/ReSaitrea", RecordingNaming.relativePath())
        assertEquals("video/mp4", RecordingNaming.MIME_TYPE)
    }
}

class StatsFormatTest {

    @Test
    fun dropRateHandlesEmptyCounters() {
        assertEquals(0.0, StatsFormat.dropRatePercent(0, 0), 0.0001)
        assertEquals(50.0, StatsFormat.dropRatePercent(5, 5), 0.0001)
        assertEquals(10.0, StatsFormat.dropRatePercent(1, 9), 0.0001)
    }

    @Test
    fun countsAreCompact() {
        assertEquals("0", StatsFormat.humanCount(0))
        assertEquals("999", StatsFormat.humanCount(999))
        assertEquals("1.0k", StatsFormat.humanCount(1_000))
        assertEquals("1.5k", StatsFormat.humanCount(1_500))
        assertEquals("2.0M", StatsFormat.humanCount(2_000_000))
    }

    @Test
    fun bytesUseBinaryUnits() {
        assertEquals("512 B", StatsFormat.humanBytes(512))
        assertEquals("1.0 KB", StatsFormat.humanBytes(1024))
        assertEquals("1.5 MB", StatsFormat.humanBytes(1024 * 1024 + 512 * 1024))
    }

    @Test
    fun durationsUseMinutesAndHours() {
        assertEquals("00:00", StatsFormat.mmss(0))
        assertEquals("00:59", StatsFormat.mmss(59_000))
        assertEquals("01:23", StatsFormat.mmss(83_000))
        assertEquals("1:01:01", StatsFormat.mmss(3_661_000))
        assertEquals("00:00", StatsFormat.mmss(-500))
    }

    @Test
    fun liveSummaryMentionsEveryCounter() {
        val summary = StatsFormat.liveSummary(sent = 1_000, dropped = 10, queueDepth = 3)
        assertTrue(summary.contains("sent 1.0k"))
        assertTrue(summary.contains("dropped 10"))
        assertTrue(summary.contains("queue 3"))
    }
}
