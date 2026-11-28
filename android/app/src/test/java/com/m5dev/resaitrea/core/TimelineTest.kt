// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PresentationClockTest {

    @Test
    fun withoutPausesTimestampsAreOnlyRebased() {
        val clock = PresentationClock()
        clock.start(atUs = 5_000_000)
        assertEquals(0, clock.toOutputTime(5_000_000))
        assertEquals(33_000, clock.toOutputTime(5_033_000))
        assertEquals(0, clock.pausedTotal)
    }

    @Test
    fun aPauseIsRemovedFromTheTimeline() {
        val clock = PresentationClock()
        clock.start(atUs = 0)
        // Frames up to 1 s are kept.
        assertEquals(1_000_000, clock.toOutputTime(1_000_000))
        clock.pause(1_000_000)
        assertTrue(clock.isPaused)
        clock.resume(4_000_000)
        assertFalse(clock.isPaused)
        assertEquals(3_000_000, clock.pausedTotal)

        // A frame captured at 4.5 s of encoder time is at 1.5 s of clip time.
        assertEquals(1_500_000, clock.toOutputTime(4_500_000))
        assertEquals(2_000_000, clock.toOutputTime(5_000_000))
    }

    @Test
    fun severalPausesAccumulate() {
        val clock = PresentationClock()
        clock.start(0)
        clock.pause(500_000)
        clock.resume(1_500_000) // 1 s paused
        clock.pause(2_000_000)
        clock.resume(2_500_000) // a further 0.5 s
        assertEquals(1_500_000, clock.pausedTotal)
        assertEquals(500_000, clock.toOutputTime(2_000_000))
    }

    @Test
    fun framesDrainedWhilePausedDoNotAdvanceTheClip() {
        val clock = PresentationClock()
        clock.start(0)
        clock.pause(1_000_000)
        // The encoder still emits a frame at 1.2 s while suspended.
        assertEquals(1_000_000, clock.toOutputTime(1_200_000))
        clock.resume(3_000_000)
        // The 2 s pause is gone: 3.1 s of encoder time is 1.1 s of clip time.
        assertEquals(1_100_000, clock.toOutputTime(3_100_000))
    }

    @Test
    fun outputNeverGoesNegative() {
        val clock = PresentationClock()
        clock.start(10_000_000)
        assertEquals(0, clock.toOutputTime(9_000_000))
    }

    @Test
    fun resumeWithoutPauseIsIgnored() {
        val clock = PresentationClock()
        clock.start(0)
        clock.resume(1_000_000)
        assertEquals(0, clock.pausedTotal)
    }

    @Test
    fun aRepeatedPauseKeepsTheFirstStart() {
        val clock = PresentationClock()
        clock.start(0)
        clock.pause(1_000_000)
        clock.pause(2_000_000)
        clock.resume(3_000_000)
        assertEquals(2_000_000, clock.pausedTotal)
    }
}

class TrimSpecTest {

    @Test
    fun fullRangeCoversTheWholeFile() {
        val spec = TrimSpec.fullRange(10_000_000)
        assertTrue(spec.isFullRange)
        assertEquals(10_000_000, spec.durationUs)
    }

    @Test
    fun createValidatesTheSelection() {
        val ok = TrimSpec.create(1_000_000, 4_000_000, 10_000_000).getOrThrow()
        assertEquals(3_000_000, ok.durationUs)
        assertFalse(ok.isFullRange)

        assertTrue(TrimSpec.create(2_000_000, 2_100_000, 10_000_000).isFailure)
        assertTrue(TrimSpec.create(0, 1_000, 0).isFailure)
    }

    @Test
    fun outOfRangeBoundsAreClamped() {
        val spec = TrimSpec.create(-5_000, 99_000_000, 10_000_000).getOrThrow()
        assertEquals(0, spec.startUs)
        assertEquals(10_000_000, spec.endUs)
        assertTrue(spec.isFullRange)
    }

    @Test
    fun clampingAgainstANewDurationKeepsTheMinimumLength() {
        val spec = TrimSpec.create(8_000_000, 9_500_000, 10_000_000).getOrThrow()
        val clamped = spec.clampedTo(8_100_000)
        assertTrue(clamped.endUs <= 8_100_000)
        assertTrue(clamped.durationUs >= 0)
    }
}
