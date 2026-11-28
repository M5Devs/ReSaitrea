// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/** One thing the recorder needs before a take can be trusted to work. */
enum class RecorderPermission(val blocking: Boolean) {
    /** Audio capture needs the microphone; a blocked grant means a silent video. */
    MIC(true),

    /** Android 13+: without it the foreground service notification is invisible. */
    NOTIFICATIONS(true),

    /** Floating pill, countdown, brush and facecam are overlay windows. */
    OVERLAY(false),

    /** Only when the facecam is enabled. */
    CAMERA(true),
}

/** Snapshot of what the system currently allows. */
data class PermissionSnapshot(
    val sdkInt: Int,
    val micGranted: Boolean,
    val notificationsGranted: Boolean,
    val overlayGranted: Boolean,
    val cameraGranted: Boolean,
) {
    val needsNotificationRequest: Boolean
        get() = sdkInt >= NOTIFICATION_SDK

    companion object {
        const val NOTIFICATION_SDK = 33
    }
}

/** Which overlay windows a set of settings will try to show. */
data class OverlayRequest(
    val floatingPill: Boolean,
    val brush: Boolean,
    val facecam: Boolean,
    val countdownSeconds: Int,
) {
    val wantsOverlay: Boolean
        get() = floatingPill || brush || facecam || countdownSeconds > 0
}

/**
 * Pure decision table for the onboarding flow, so the ordering and the
 * "blocking" rules can be unit-tested without an Activity.
 *
 * The order matters to the user: the microphone prompt explains the audio, the
 * notification prompt explains why the recorder stays alive, and the overlay
 * prompt explains the floating controls - each with its own button.
 */
object RecorderRequirements {
    fun missing(
        snapshot: PermissionSnapshot,
        overlays: OverlayRequest,
        cameraRequested: Boolean,
    ): List<RecorderPermission> = buildList {
        if (!snapshot.micGranted) add(RecorderPermission.MIC)
        if (snapshot.needsNotificationRequest && !snapshot.notificationsGranted) {
            add(RecorderPermission.NOTIFICATIONS)
        }
        if (cameraRequested && !snapshot.cameraGranted) add(RecorderPermission.CAMERA)
        if (overlays.wantsOverlay && !snapshot.overlayGranted) add(RecorderPermission.OVERLAY)
    }

    /** Requirements that must be granted before capture may start. */
    fun blocking(requirements: List<RecorderPermission>): List<RecorderPermission> =
        requirements.filter { it.blocking }

    /** Overlay-free settings still work, so this is only a warning. */
    fun canRecordWithout(requirement: RecorderPermission): Boolean =
        requirement == RecorderPermission.OVERLAY
}
