// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.RecordingNaming
import java.io.File
import java.io.FileInputStream

/**
 * Imports a finished file into the gallery.
 *
 * The row is created with `IS_PENDING = 1`, the bytes are copied into it, and
 * only then is the flag cleared to `0`. Until that last update other apps cannot
 * see the item, so a half-copied file never shows up as a broken recording.
 */
object MediaStoreExport {
    private const val TAG = "ReSaitreaExport"

    fun publish(
        context: Context,
        file: File,
        displayName: String,
        deleteSource: Boolean = true,
    ): Uri? {
        if (!file.exists() || file.length() == 0L) {
            Log.w(TAG, "nothing to publish: ${file.absolutePath}")
            return null
        }
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            publishScoped(context, file, displayName, deleteSource)
        } else {
            publishLegacy(file, displayName, deleteSource)
        }
    }

    @androidx.annotation.RequiresApi(Build.VERSION_CODES.Q)
    private fun publishScoped(
        context: Context,
        file: File,
        displayName: String,
        deleteSource: Boolean,
    ): Uri? {
        val resolver = context.contentResolver
        val collection = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        val values = ContentValues().apply {
            put(MediaStore.Video.Media.DISPLAY_NAME, displayName)
            put(MediaStore.Video.Media.MIME_TYPE, RecordingNaming.MIME_TYPE)
            put(MediaStore.Video.Media.RELATIVE_PATH, RecordingNaming.relativePath())
            put(MediaStore.Video.Media.IS_PENDING, 1)
        }
        val uri = resolver.insert(collection, values) ?: return null
        return try {
            resolver.openOutputStream(uri)?.use { output ->
                FileInputStream(file).use { input -> input.copyTo(output) }
                output.flush()
            } ?: run {
                resolver.delete(uri, null, null)
                return null
            }
            val cleared = resolver.update(
                uri,
                ContentValues().apply { put(MediaStore.Video.Media.IS_PENDING, 0) },
                null,
                null,
            )
            if (cleared <= 0) Log.w(TAG, "could not clear IS_PENDING on $uri")
            if (deleteSource) file.delete()
            uri
        } catch (error: Exception) {
            Log.e(TAG, "publish failed", error)
            runCatching { resolver.delete(uri, null, null) }
            null
        }
    }

    @Suppress("DEPRECATION")
    private fun publishLegacy(file: File, displayName: String, deleteSource: Boolean): Uri? {
        val directory = File(
            Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DCIM),
            RecordingNaming.ALBUM,
        )
        if (!directory.exists() && !directory.mkdirs()) {
            Log.e(TAG, "cannot create ${directory.absolutePath}")
            return null
        }
        val target = File(directory, displayName)
        return try {
            file.copyTo(target, overwrite = true)
            if (deleteSource) file.delete()
            Uri.fromFile(target)
        } catch (error: Exception) {
            Log.e(TAG, "legacy publish failed", error)
            null
        }
    }
}
