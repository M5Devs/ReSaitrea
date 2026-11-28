// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea

import android.app.Application
import android.app.NotificationChannel
import android.app.NotificationManager
import android.os.Build
import com.m5dev.resaitrea.crash.CrashHandler

class ReSaitreaApp : Application() {
    override fun onCreate() {
        super.onCreate()
        // Before anything else, so a crash during startup is reported too.
        CrashHandler.install(this)
        createChannels()
    }

    private fun createChannels() = ensureChannel(this)

    companion object {
        const val CHANNEL_RECORDING = "resaitrea_recording"
        const val NOTIFICATION_ID = 4201

        /**
         * Creates the recording channel when it is missing.
         *
         * The foreground service calls this too: a service can be started by the
         * tile before any activity ran, and posting to a missing channel is a
         * silent no-op - which looked like "the notification never appears".
         */
        fun ensureChannel(context: android.content.Context) {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
            val manager = context.getSystemService(NotificationManager::class.java) ?: return
            if (manager.getNotificationChannel(CHANNEL_RECORDING) != null) return
            manager.createNotificationChannel(
                NotificationChannel(
                    CHANNEL_RECORDING,
                    context.getString(R.string.notification_channel_recording),
                    NotificationManager.IMPORTANCE_LOW,
                ).apply {
                    description = context.getString(R.string.notification_channel_recording_desc)
                    setShowBadge(false)
                    enableVibration(false)
                },
            )
        }
    }
}
