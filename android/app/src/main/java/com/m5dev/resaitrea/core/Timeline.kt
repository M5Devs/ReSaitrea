// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/**
 * Maps encoder timestamps (microseconds, monotonic from boot) onto the
 * recording timeline.
 *
 * Pause is implemented by not feeding the encoders, so their timestamps keep
 * running while wall time is "paused". Subtracting the paused spans keeps the
 * MP4 timeline continuous instead of leaving a black gap: a clip paused for ten
 * seconds plays as if the pause never happened.
 */
class PresentationClock {
    private val pauseStarts = ArrayList<Long>()
    private var pausedTotalUs: Long = 0
    private var startUs: Long? = null

    val pausedTotal: Long get() = pausedTotalUs

    val isPaused: Boolean get() = pauseStarts.isNotEmpty()

    fun start(atUs: Long) {
        startUs = atUs
        pauseStarts.clear()
        pausedTotalUs = 0
    }

    fun pause(atUs: Long) {
        if (pauseStarts.isEmpty()) {
            pauseStarts.add(atUs)
        }
    }

    fun resume(atUs: Long) {
        val pausedAt = pauseStarts.removeLastOrNull() ?: return
        pausedTotalUs += (atUs - pausedAt).coerceAtLeast(0)
    }

    /**
     * Output timestamp for a sample captured at `rawUs`. Samples that arrive
     * while the clock is paused (an encoder draining its queue) are pinned to
     * the moment of the pause so they stay ahead of nothing.
     */
    fun toOutputTime(rawUs: Long): Long {
        val origin = startUs ?: return rawUs
        var shift = pausedTotalUs
        // Samples taken after a pause that has not been closed yet are clamped.
        val openPause = pauseStarts.lastOrNull()
        if (openPause != null) {
            shift += (rawUs - openPause).coerceAtLeast(0)
        }
        val shifted = rawUs - origin - shift
        return shifted.coerceAtLeast(0)
    }
}

/** Parsing and range rules for the quick-trim screen. */
data class TrimSpec(
    val startUs: Long,
    val endUs: Long,
    val sourceDurationUs: Long,
) {
    val durationUs: Long get() = (endUs - startUs).coerceAtLeast(0)
    val isFullRange: Boolean get() = startUs <= 0L && endUs >= sourceDurationUs

    fun clampedTo(durationUs: Long): TrimSpec {
        val end = endUs.coerceAtMost(durationUs)
        val start = startUs.coerceIn(0L, (end - MIN_DURATION_US).coerceAtLeast(0L))
        return TrimSpec(start, end, durationUs)
    }

    companion object {
        const val MIN_DURATION_US = 250_000L

        fun fullRange(durationUs: Long): TrimSpec = TrimSpec(0L, durationUs, durationUs)

        fun create(startUs: Long, endUs: Long, sourceDurationUs: Long): Result<TrimSpec> {
            if (sourceDurationUs <= 0L) {
                return Result.failure(IllegalArgumentException("empty recording"))
            }
            val start = startUs.coerceIn(0L, sourceDurationUs)
            val end = endUs.coerceIn(0L, sourceDurationUs)
            if (end - start < MIN_DURATION_US) {
                return Result.failure(
                    IllegalArgumentException("selection must be at least 0.25 s"),
                )
            }
            return Result.success(TrimSpec(start, end, sourceDurationUs))
        }
    }
}
