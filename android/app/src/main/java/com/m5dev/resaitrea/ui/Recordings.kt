// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import android.content.ContentUris
import android.content.Context
import android.net.Uri
import android.os.Build
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.RecordingNaming
import java.io.File

/** One finished recording, as listed on the home screen. */
data class RecordingItem(
    val uri: Uri,
    val name: String,
    val sizeBytes: Long,
    val durationMs: Long,
    val addedAtSeconds: Long,
)

/**
 * Reads the recordings the app produced, from `MediaStore` on Android 10+ and
 * from the public DCIM folder on older releases.
 */
object Recordings {
    private const val TAG = "ReSaitreaRecordings"

    fun query(context: Context): List<RecordingItem> = try {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            queryScoped(context)
        } else {
            queryLegacy()
        }
    } catch (error: SecurityException) {
        Log.w(TAG, "no permission to list recordings", error)
        emptyList()
    } catch (error: Exception) {
        Log.e(TAG, "listing recordings failed", error)
        emptyList()
    }

    @androidx.annotation.RequiresApi(Build.VERSION_CODES.Q)
    private fun queryScoped(context: Context): List<RecordingItem> {
        val resolver = context.contentResolver
        val collection = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        val projection = arrayOf(
            MediaStore.Video.Media._ID,
            MediaStore.Video.Media.DISPLAY_NAME,
            MediaStore.Video.Media.SIZE,
            MediaStore.Video.Media.DURATION,
            MediaStore.Video.Media.DATE_ADDED,
        )
        val selection = "${MediaStore.Video.Media.RELATIVE_PATH} LIKE ?"
        val args = arrayOf("%${RecordingNaming.ALBUM}%")
        val items = ArrayList<RecordingItem>()
        resolver.query(
            collection,
            projection,
            selection,
            args,
            "${MediaStore.Video.Media.DATE_ADDED} DESC",
        )?.use { cursor ->
            val idIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media._ID)
            val nameIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.DISPLAY_NAME)
            val sizeIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.SIZE)
            val durationIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.DURATION)
            val addedIndex = cursor.getColumnIndexOrThrow(MediaStore.Video.Media.DATE_ADDED)
            while (cursor.moveToNext()) {
                val id = cursor.getLong(idIndex)
                items.add(
                    RecordingItem(
                        uri = ContentUris.withAppendedId(collection, id),
                        name = cursor.getString(nameIndex) ?: "recording",
                        sizeBytes = cursor.getLong(sizeIndex),
                        durationMs = cursor.getLong(durationIndex),
                        addedAtSeconds = cursor.getLong(addedIndex),
                    ),
                )
            }
        }
        return items
    }

    @Suppress("DEPRECATION")
    private fun queryLegacy(): List<RecordingItem> {
        val directory = File(
            android.os.Environment.getExternalStoragePublicDirectory(
                android.os.Environment.DIRECTORY_DCIM,
            ),
            RecordingNaming.ALBUM,
        )
        if (!directory.isDirectory) return emptyList()
        return directory.listFiles { file -> file.extension == RecordingNaming.EXTENSION }
            ?.sortedByDescending { it.lastModified() }
            ?.map { file ->
                RecordingItem(
                    uri = Uri.fromFile(file),
                    name = file.name,
                    sizeBytes = file.length(),
                    durationMs = 0L,
                    addedAtSeconds = file.lastModified() / 1000,
                )
            }
            ?: emptyList()
    }

    fun exists(context: Context, uri: Uri): Boolean = try {
        context.contentResolver.openAssetFileDescriptor(uri, "r")?.use { true } ?: false
    } catch (error: Exception) {
        false
    }
}
