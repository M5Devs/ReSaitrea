// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.service

import android.content.Context
import android.net.Uri
import android.util.Log
import com.m5dev.resaitrea.capture.Mp4Repairer
import com.m5dev.resaitrea.capture.PrivateFileRecordingTarget
import com.m5dev.resaitrea.capture.RecordingJournalStore
import com.m5dev.resaitrea.capture.RepairOutcome
import java.io.File

/**
 * Rebuilds takes that were interrupted before the muxer could finalise.
 *
 * Every recording leaves a journal entry while it runs, so this runs on service
 * creation: for each stale entry the destination (a pending `MediaStore` row or
 * a working file) is handed to [Mp4Repairer], and a successful rebuild is
 * published to the gallery so the user does not have to know the file was ever
 * broken.
 */
object RecordingRecovery {
    private const val TAG = "ReSaitreaRecovery"

    /** Files written this recently may be an in-flight recording. */
    private const val ACTIVE_GRACE_MS = 2L * 60L * 1000L

    fun recover(context: Context, assumedFps: Int = 30): List<RepairOutcome> {
        val outcomes = ArrayList<RepairOutcome>()
        val journal = RecordingJournalStore.pending(context)
        val claimed = HashSet<String>()
        for (entry in journal) {
            val outcome = when {
                entry.pendingUri != null -> Mp4Repairer.repairPending(
                    context,
                    Uri.parse(entry.pendingUri),
                    entry.displayName,
                    assumedFps,
                )
                entry.workingFile != null -> {
                    val file = File(entry.workingFile)
                    claimed.add(file.absolutePath)
                    if (!file.exists()) {
                        RepairOutcome(false, error = "the working file is gone")
                    } else {
                        Mp4Repairer.repairFile(context, file, entry.displayName, assumedFps)
                    }
                }
                else -> RepairOutcome(false, error = "journal entry without a destination")
            }
            if (outcome.ok) {
                entry.workingFile?.let { File(it).delete() }
                Log.i(TAG, "recovered ${entry.displayName} from ${entry.id}")
            } else {
                Log.w(TAG, "could not recover ${entry.displayName}: ${outcome.error}")
            }
            RecordingJournalStore.remove(context, entry.id)
            outcomes.add(outcome)
        }

        // Files without a journal entry (older builds, or a crash while writing it).
        val leftover = File(context.filesDir, PrivateFileRecordingTarget.DIRECTORY)
            .listFiles { _, name -> name.startsWith("inprogress-") && name.endsWith(".mp4") }
            ?.toList()
            .orEmpty()
        val now = System.currentTimeMillis()
        for (file in leftover) {
            if (file.absolutePath in claimed) continue
            // A file touched moments ago belongs to a take that is still running.
            if (now - file.lastModified() < ACTIVE_GRACE_MS) continue
            val outcome = Mp4Repairer.repairFile(context, file, "recovered-${file.name}", assumedFps)
            if (outcome.ok) file.delete()
            outcomes.add(outcome)
        }
        return outcomes
    }
}
