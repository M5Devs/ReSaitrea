// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.service

import android.annotation.SuppressLint
import android.app.PendingIntent
import android.content.Intent
import android.os.Build
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import androidx.annotation.RequiresApi
import com.m5dev.resaitrea.MainActivity

/**
 * Quick Settings tile: one tap to start (through the consent screen, which
 * Android requires) and one tap to stop.
 */
@RequiresApi(Build.VERSION_CODES.N)
class QuickRecordTileService : TileService() {

    override fun onStartListening() {
        super.onStartListening()
        updateTile()
    }

    @SuppressLint("StartActivityAndCollapseDeprecated")
    override fun onClick() {
        super.onClick()
        if (RecordingService.running) {
            RecordingService.command(this, RecordingService.ACTION_STOP)
            updateTile()
            return
        }
        val intent = Intent(this, MainActivity::class.java).apply {
            action = MainActivity.ACTION_REQUEST_RECORD
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            startActivityAndCollapse(
                PendingIntent.getActivity(
                    this,
                    0,
                    intent,
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                ),
            )
        } else {
            @Suppress("DEPRECATION")
            startActivityAndCollapse(intent)
        }
    }

    private fun updateTile() {
        val tile: Tile = qsTile ?: return
        val recording = RecordingService.running
        tile.state = if (recording) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
        tile.label = getString(com.m5dev.resaitrea.R.string.tile_label)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            tile.subtitle = if (recording) "Recording" else "Idle"
        }
        tile.updateTile()
    }
}
