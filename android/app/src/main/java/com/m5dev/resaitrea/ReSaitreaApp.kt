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

    private fun createChannels() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val manager = getSystemService(NotificationManager::class.java) ?: return
        manager.createNotificationChannel(
            NotificationChannel(
                CHANNEL_RECORDING,
                getString(R.string.notification_channel_recording),
                NotificationManager.IMPORTANCE_LOW,
            ).apply {
                description = getString(R.string.notification_channel_recording_desc)
                setShowBadge(false)
                enableVibration(false)
            },
        )
    }

    companion object {
        const val CHANNEL_RECORDING = "resaitrea_recording"
        const val NOTIFICATION_ID = 4201
    }
}
