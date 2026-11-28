// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The onboarding rules: which permissions the configured features need, in
 * which order, and which of them may be skipped.
 */
class RecorderRequirementsTest {

    private fun snapshot(
        sdkInt: Int = 33,
        mic: Boolean = false,
        notifications: Boolean = false,
        overlay: Boolean = false,
        camera: Boolean = false,
    ) = PermissionSnapshot(
        sdkInt = sdkInt,
        micGranted = mic,
        notificationsGranted = notifications,
        overlayGranted = overlay,
        cameraGranted = camera,
    )

    private val noOverlays = OverlayRequest(
        floatingPill = false,
        brush = false,
        facecam = false,
        countdownSeconds = 0,
    )

    @Test
    fun `nothing is missing when everything is granted`() {
        val missing = RecorderRequirements.missing(
            snapshot(mic = true, notifications = true, overlay = true, camera = true),
            noOverlays,
            cameraRequested = false,
        )
        assertTrue(missing.isEmpty())
    }

    @Test
    fun `mic comes before notifications`() {
        val missing = RecorderRequirements.missing(snapshot(), noOverlays, cameraRequested = false)
        assertEquals(
            listOf(RecorderPermission.MIC, RecorderPermission.NOTIFICATIONS),
            missing,
        )
    }

    @Test
    fun `notification permission is only required from android 13`() {
        val android12 = RecorderRequirements.missing(
            snapshot(sdkInt = 32, mic = true),
            noOverlays,
            cameraRequested = false,
        )
        assertTrue(android12.isEmpty())

        val android13 = RecorderRequirements.missing(
            snapshot(sdkInt = 33, mic = true),
            noOverlays,
            cameraRequested = false,
        )
        assertEquals(listOf(RecorderPermission.NOTIFICATIONS), android13)
    }

    @Test
    fun `overlay is only requested when a feature needs it`() {
        val withPill = RecorderRequirements.missing(
            snapshot(mic = true, notifications = true),
            noOverlays.copy(floatingPill = true),
            cameraRequested = false,
        )
        assertEquals(listOf(RecorderPermission.OVERLAY), withPill)

        val countdownOnly = RecorderRequirements.missing(
            snapshot(mic = true, notifications = true),
            noOverlays.copy(countdownSeconds = 3),
            cameraRequested = false,
        )
        assertEquals(listOf(RecorderPermission.OVERLAY), countdownOnly)
    }

    @Test
    fun `camera is only required when the facecam is on`() {
        val off = RecorderRequirements.missing(
            snapshot(mic = true, notifications = true),
            noOverlays.copy(facecam = false),
            cameraRequested = false,
        )
        assertTrue(off.isEmpty())

        val on = RecorderRequirements.missing(
            snapshot(mic = true, notifications = true),
            noOverlays.copy(facecam = true),
            cameraRequested = true,
        )
        assertEquals(
            listOf(RecorderPermission.CAMERA, RecorderPermission.OVERLAY),
            on,
        )
    }

    @Test
    fun `only overlay may be skipped`() {
        assertTrue(RecorderRequirements.canRecordWithout(RecorderPermission.OVERLAY))
        assertFalse(RecorderRequirements.canRecordWithout(RecorderPermission.MIC))
        assertFalse(RecorderRequirements.canRecordWithout(RecorderPermission.NOTIFICATIONS))
        assertFalse(RecorderRequirements.canRecordWithout(RecorderPermission.CAMERA))
    }

    @Test
    fun `blocking requirements exclude the overlay`() {
        val filtered = RecorderRequirements.blocking(
            listOf(
                RecorderPermission.MIC,
                RecorderPermission.OVERLAY,
                RecorderPermission.NOTIFICATIONS,
            ),
        )
        assertEquals(
            listOf(RecorderPermission.MIC, RecorderPermission.NOTIFICATIONS),
            filtered,
        )
    }
}
