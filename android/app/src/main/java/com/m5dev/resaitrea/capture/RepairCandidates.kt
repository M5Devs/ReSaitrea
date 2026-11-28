// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.Context
import android.net.Uri
import android.os.Build
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.RecordingNaming
import java.io.File

/** A recording that looks incomplete and can be handed to the repair tool. */
data class RepairCandidate(
    val name: String,
    val uri: Uri? = null,
    val file: File? = null,
    val reason: String,
)

/**
 * Finds recordings that will not play.
 *
 * Three sources, because a broken take can end up in three places: a working
 * file left by a crash, a `MediaStore` row that is still pending, and a
 * published row whose size or duration is zero.
 */
object RepairCandidates {
    private const val TAG = "ReSaitreaCandidates"

    fun scan(context: Context): List<RepairCandidate> {
        val candidates = ArrayList<RepairCandidate>()
        candidates += pendingFiles(context)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            candidates += scopedRows(context)
        }
        return candidates
    }

    private fun pendingFiles(context: Context): List<RepairCandidate> {
        val directory = File(context.filesDir, PrivateFileRecordingTarget.DIRECTORY)
        val files = directory.listFiles { _, name ->
            name.startsWith("inprogress-") && name.endsWith(".mp4")
        }?.toList().orEmpty()
        return files.mapNotNull { file ->
            if (file.length() < MIN_BYTES) {
                runCatching { file.delete() }
                null
            } else {
                RepairCandidate(
                    name = file.name,
                    file = file,
                    reason = "interrupted take",
                )
            }
        }
    }

    @androidx.annotation.RequiresApi(Build.VERSION_CODES.Q)
    private fun scopedRows(context: Context): List<RepairCandidate> {
        val resolver = context.contentResolver
        val collection = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        val projection = arrayOf(
            MediaStore.Video.Media._ID,
            MediaStore.Video.Media.DISPLAY_NAME,
            MediaStore.Video.Media.SIZE,
            MediaStore.Video.Media.DURATION,
            MediaStore.Video.Media.IS_PENDING,
            MediaStore.Video.Media.DATE_ADDED,
        )
        val selection = "${MediaStore.Video.Media.RELATIVE_PATH} LIKE ?"
        val args = arrayOf("%${RecordingNaming.ALBUM}%")
        val items = ArrayList<RepairCandidate>()
        try {
            resolver.query(collection, projection, selection, args, null)?.use { cursor ->
                val idIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media._ID)
                val nameIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.DISPLAY_NAME)
                val sizeIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.SIZE)
                val durationIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.DURATION)
                val pendingIndex = cursor.getColumnIndex(MediaStore.Video.Media.IS_PENDING)
                val addedIndex = cursor.getColumnIndex(MediaStore.Video.Media.DATE_ADDED)
                val nowSeconds = System.currentTimeMillis() / 1000
                while (cursor.moveToNext()) {
                    val size = cursor.getLong(sizeIndex)
                    val duration = cursor.getLong(durationIndex)
                    val pending = if (pendingIndex >= 0) cursor.getInt(pendingIndex) else 0
                    val addedAt = if (addedIndex >= 0) cursor.getLong(addedIndex) else 0L
                    // A pending row that was just created is a live recording,
                    // not a broken one.
                    if (pending != 0 && nowSeconds - addedAt < LIVE_GRACE_SECONDS) continue
                    if (size >= MIN_BYTES && duration > 0L && pending == 0) continue
                    items.add(
                        RepairCandidate(
                            name = cursor.getString(nameIndex) ?: "recording",
                            uri = android.content.ContentUris.withAppendedId(
                                collection,
                                cursor.getLong(idIndex),
                            ),
                            reason = when {
                                pending != 0 -> "never finished writing"
                                size < MIN_BYTES -> "empty file"
                                else -> "no readable duration"
                            },
                        ),
                    )
                }
            }
        } catch (error: Exception) {
            Log.w(TAG, "cannot list recordings for repair", error)
        }
        return items
    }

    private const val MIN_BYTES = 1_024L
    private const val LIVE_GRACE_SECONDS = 15L * 60L
}
