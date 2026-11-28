// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AudioMixTest {

    @Test
    fun mixingAddsBothSources() {
        val mic = shortArrayOf(1_000, -2_000, 3_000)
        val playback = shortArrayOf(500, 500, -500)
        assertArrayEquals(shortArrayOf(1_500, -1_500, 2_500), AudioMix.mix(mic, playback))
    }

    @Test
    fun loudSourcesClipInsteadOfWrapping() {
        val mic = shortArrayOf(Short.MAX_VALUE.toShort())
        val playback = shortArrayOf(Short.MAX_VALUE.toShort())
        assertArrayEquals(shortArrayOf(Short.MAX_VALUE), AudioMix.mix(mic, playback))

        val quiet = shortArrayOf(Short.MIN_VALUE.toShort())
        assertArrayEquals(shortArrayOf(Short.MIN_VALUE), AudioMix.mix(quiet, quiet))
    }

    @Test
    fun shorterSourcesArePaddedWithSilence() {
        val mic = shortArrayOf(1_000, 1_000, 1_000, 1_000)
        val playback = shortArrayOf(1_000, 1_000)
        assertArrayEquals(shortArrayOf(2_000, 2_000, 1_000, 1_000), AudioMix.mix(mic, playback))

        val reversed = AudioMix.mix(shortArrayOf(1_000), shortArrayOf(1_000, 1_000, 1_000))
        assertArrayEquals(shortArrayOf(2_000, 1_000, 1_000), reversed)
    }

    @Test
    fun gainsScaleEachSource() {
        val mic = shortArrayOf(1_000)
        val playback = shortArrayOf(1_000)
        assertArrayEquals(
            shortArrayOf(500),
            AudioMix.mix(mic, playback, micGain = 0.5f, playbackGain = 0f),
        )
        assertArrayEquals(
            shortArrayOf(3_000),
            AudioMix.mix(mic, playback, micGain = 1f, playbackGain = 2f),
        )
    }

    @Test
    fun missingPlaybackLeavesTheMicUntouched() {
        val mic = shortArrayOf(5, -5, 7)
        assertArrayEquals(mic, AudioMix.mix(mic, null))
        assertArrayEquals(mic, AudioMix.mix(mic, ShortArray(0)))
    }

    @Test
    fun silenceIsDetected() {
        assertEquals(0.0, AudioMix.rms(ShortArray(16)), 0.0001)
        assertTrue(AudioMix.isSilent(ShortArray(16)))
        assertFalse(AudioMix.isSilent(shortArrayOf(10_000, -10_000)))
        assertTrue(AudioMix.rms(shortArrayOf(Short.MAX_VALUE)) in 0.99..1.01)
    }

    @Test
    fun resamplingKeepsTheDuration() {
        val input = ShortArray(441) { it.toShort() }
        val output = AudioMix.resample(input, 44_100, 48_000, channels = 1)
        assertEquals(480, output.size)
    }

    @Test
    fun resamplingToTheSameRateIsANoOp() {
        val input = shortArrayOf(1, 2, 3, 4)
        assertArrayEquals(input, AudioMix.resample(input, 48_000, 48_000, channels = 2))
    }

    @Test
    fun resamplingPreservesInterleavedChannels() {
        val stereo = shortArrayOf(0, 100, 0, 100, 0, 100, 0, 100)
        val output = AudioMix.resample(stereo, 44_100, 22_050, channels = 2)
        assertEquals(4, output.size)
        for (index in output.indices) {
            val expected = if (index % 2 == 0) 0 else 100
            assertEquals(expected.toShort(), output[index])
        }
    }
}

class NalFormattingTest {

    private fun annexB(vararg units: ByteArray): ByteArray {
        val out = ArrayList<Byte>()
        for (unit in units) {
            out.add(0); out.add(0); out.add(0); out.add(1)
            unit.forEach { out.add(it) }
        }
        return out.toByteArray()
    }

    private fun avcc(vararg units: ByteArray): ByteArray {
        val out = ArrayList<Byte>()
        for (unit in units) {
            val size = unit.size
            out.add(((size shr 24) and 0xFF).toByte())
            out.add(((size shr 16) and 0xFF).toByte())
            out.add(((size shr 8) and 0xFF).toByte())
            out.add((size and 0xFF).toByte())
            unit.forEach { out.add(it) }
        }
        return out.toByteArray()
    }

    @Test
    fun framingIsDetected() {
        val idr = byteArrayOf(0x65, 1, 2, 3)
        assertTrue(NalFormatting.isAnnexB(annexB(idr)))
        assertFalse(NalFormatting.isAnnexB(avcc(idr)))
        assertFalse(NalFormatting.isAnnexB(ByteArray(2)))
    }

    @Test
    fun avccIsConvertedToAnnexB() {
        val idr = byteArrayOf(0x65, 0x11, 0x22)
        val p = byteArrayOf(0x41, 0x33)
        val converted = NalFormatting.avccToAnnexB(avcc(idr, p))
        assertArrayEquals(annexB(idr, p), converted)
        assertTrue(NalFormatting.isAnnexB(converted))
    }

    @Test
    fun truncatedLengthPrefixedDataStopsCleanly() {
        // A unit whose declared length overruns the buffer is dropped, not copied.
        val valid = avcc(byteArrayOf(0x65, 1))
        val truncated = valid.copyOf(valid.size - 1)
        assertTrue(NalFormatting.avccToAnnexB(truncated).isEmpty())

        // A unit followed by garbage keeps only the complete unit.
        val withGarbage = valid + byteArrayOf(0, 0, 9)
        assertArrayEquals(annexB(byteArrayOf(0x65, 1)), NalFormatting.avccToAnnexB(withGarbage))
    }

    @Test
    fun nalTypesAreListed() {
        val sps = byteArrayOf(0x67, 0x42, 0x00, 0x1F)
        val pps = byteArrayOf(0x68, 0xCE.toByte())
        val idr = byteArrayOf(0x65, 0x88.toByte())
        val nonIdr = byteArrayOf(0x41, 0x9A.toByte())
        val buffer = annexB(sps, pps, idr, nonIdr)
        assertEquals(listOf(7, 8, 5, 1), NalFormatting.nalUnitTypes(buffer))
    }

    @Test
    fun keyframesAreRecognisedFromIdrSlices() {
        assertTrue(NalFormatting.containsKeyFrame(annexB(byteArrayOf(0x65, 1))))
        assertTrue(NalFormatting.containsKeyFrame(annexB(byteArrayOf(0x67, 1, 2))))
        assertFalse(NalFormatting.containsKeyFrame(annexB(byteArrayOf(0x41, 1))))
        assertFalse(NalFormatting.containsKeyFrame(ByteArray(0)))
    }

    @Test
    fun theCodecConfigRecordCarriesSpsAndPps() {
        val sps = byteArrayOf(0x67, 0x42, 0xC0.toByte(), 0x1F)
        val pps = byteArrayOf(0x68, 0xCE.toByte(), 0x3C)
        val record = NalFormatting.codecConfigRecord(sps, pps)
        assertEquals(1, record[0].toInt())
        assertEquals(0x42, record[1].toInt())
        assertEquals(0xC0.toByte(), record[2])
        assertEquals(0x1F, record[3].toInt())
        assertEquals(0xFF, record[4].toInt() and 0xFF)
        assertEquals(0xE1, record[5].toInt() and 0xFF)
        assertEquals(sps.size, ((record[6].toInt() and 0xFF) shl 8) or (record[7].toInt() and 0xFF))
        assertEquals(sps[0], record[8])
        val ppsOffset = 8 + sps.size + 1
        assertEquals(pps.size, ((record[ppsOffset].toInt() and 0xFF) shl 8) or
            (record[ppsOffset + 1].toInt() and 0xFF))
    }
}

class CountdownStateTest {

    @Test
    fun countsDownToZero() {
        val state = CountdownState(3)
        assertEquals(3, state.remaining)
        assertEquals(2, state.tick())
        assertEquals(1, state.tick())
        assertEquals(null, state.tick())
        assertTrue(state.isFinished)
    }

    @Test
    fun zeroSecondsFinishesImmediately() {
        val state = CountdownState(0)
        assertEquals(null, state.tick())
        assertTrue(state.isFinished)
    }

    @Test
    fun cancellingStopsTheCountdown() {
        val state = CountdownState(5)
        state.cancel()
        assertTrue(state.isFinished)
        assertEquals(null, state.tick())
    }
}

class OverlayGeometryTest {

    @Test
    fun clampingKeepsTheBubbleOnScreen() {
        val geometry = OverlayGeometry(1080, 2400)
        assertEquals(0f to 0f, geometry.clampTopLeft(-40f, -40f, 200, 200))
        assertEquals(880f to 2200f, geometry.clampTopLeft(5_000f, 9_000f, 200, 200))
        assertEquals(100f to 100f, geometry.clampTopLeft(100f, 100f, 200, 200))
    }

    @Test
    fun facecamSizeFollowsTheShortEdge() {
        val geometry = OverlayGeometry(1080, 2400)
        assertEquals(237, geometry.facecamSize(22f))
    }

    @Test
    fun facecamSizeIsBounded() {
        val geometry = OverlayGeometry(1080, 2400)
        assertEquals(96, geometry.facecamSize(1f))
        assertTrue(geometry.facecamSize(90f) <= 1080 / 2)
    }

    @Test
    fun snappingChoosesTheNearestEdge() {
        val geometry = OverlayGeometry(1080, 2400)
        val (leftX, _) = geometry.snapToEdge(30f, 300f, 200, 200)
        assertEquals(16f, leftX)
        val (rightX, _) = geometry.snapToEdge(800f, 300f, 200, 200)
        assertEquals(864f, rightX)
    }
}
