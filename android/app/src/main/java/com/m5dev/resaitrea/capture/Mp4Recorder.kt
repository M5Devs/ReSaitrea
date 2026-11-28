// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.ContentValues
import android.content.Context
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaMuxer
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.RecordingNaming
import java.io.File
import java.io.FileInputStream

/**
 * MP4 writer for one recording.
 *
 * Frames from the video and audio encoders arrive on two threads, and
 * `MediaMuxer` is not thread-safe, so every write goes through [write] under one
 * lock. Tracks are added as soon as each encoder reports its format; the muxer
 * starts when all expected tracks are known (audio may be disabled or may fail
 * to open, which must not block the video track).
 */
class Mp4Recorder(
    private val file: File,
    private val expectAudio: Boolean,
) {
    private val lock = Any()
    private var muxer: MediaMuxer? = null
    private var started = false
    private var videoTrack = -1
    private var audioTrack = -1
    private var videoFormatKnown = false
    private var audioFormatKnown = false
    private var bytesWritten = 0L
    private var framesWritten = 0L

    val isStarted: Boolean get() = synchronized(lock) { started }
    val outputFile: File get() = file

    val trackCount: Int get() = synchronized(lock) {
        (if (videoTrack >= 0) 1 else 0) + (if (audioTrack >= 0) 1 else 0)
    }

    fun addVideoTrack(format: MediaFormat) = synchronized(lock) {
        if (videoFormatKnown) return
        muxer = MediaMuxer(file.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        videoTrack = muxer!!.addTrack(format)
        videoFormatKnown = true
        maybeStartLocked()
    }

    fun addAudioTrack(format: MediaFormat) = synchronized(lock) {
        if (audioFormatKnown) return
        if (muxer == null) {
            muxer = MediaMuxer(file.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        }
        audioTrack = muxer!!.addTrack(format)
        audioFormatKnown = true
        maybeStartLocked()
    }

    /** Called when the audio encoder never came up so the muxer is not held back. */
    fun skipAudio() = synchronized(lock) {
        audioFormatKnown = true
        maybeStartLocked()
    }

    private fun maybeStartLocked() {
        if (started) return
        if (!videoFormatKnown) return
        if (expectAudio && !audioFormatKnown) return
        if (muxer == null) return
        try {
            muxer!!.start()
            started = true
        } catch (error: IllegalStateException) {
            Log.e(TAG, "muxer start failed", error)
        }
    }

    /** Writes one sample; timestamps are already pause-compensated. */
    fun write(track: Int, buffer: java.nio.ByteBuffer, info: MediaCodec.BufferInfo): Boolean =
        synchronized(lock) {
            if (!started || muxer == null || track < 0) return false
            if (info.size <= 0) return false
            return try {
                muxer!!.writeSampleData(track, buffer, info)
                bytesWritten += info.size
                framesWritten++
                true
            } catch (error: IllegalStateException) {
                Log.e(TAG, "writeSampleData failed", error)
                false
            }
        }

    val bytes: Long get() = synchronized(lock) { bytesWritten }
    val frames: Long get() = synchronized(lock) { framesWritten }

    val videoTrackIndex: Int get() = synchronized(lock) { videoTrack }
    val audioTrackIndex: Int get() = synchronized(lock) { audioTrack }

    /** Stops the muxer and returns the finished file size. */
    fun stop(): Long = synchronized(lock) {
        var size = 0L
        try {
            if (started) {
                muxer?.stop()
            }
        } catch (error: IllegalStateException) {
            Log.e(TAG, "muxer stop failed", error)
        } finally {
            try {
                muxer?.release()
            } catch (error: IllegalStateException) {
                Log.e(TAG, "muxer release failed", error)
            }
            muxer = null
            started = false
        }
        size = if (file.exists()) file.length() else 0L
        size
    }

    companion object {
        private const val TAG = "ReSaitreaMuxer"
    }
}

/** Moves a finished recording into `DCIM/ReSaitrea` and returns its Uri. */
object MediaStoreExport {
    private const val TAG = "ReSaitreaExport"

    fun publish(context: Context, file: File, displayName: String): Uri? {
        if (!file.exists() || file.length() == 0L) {
            Log.w(TAG, "nothing to publish: ${file.absolutePath}")
            return null
        }
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            publishScoped(context, file, displayName)
        } else {
            publishLegacy(file, displayName)
        }
    }

    private fun publishScoped(context: Context, file: File, displayName: String): Uri? {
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
            }
            values.clear()
            values.put(MediaStore.Video.Media.IS_PENDING, 0)
            resolver.update(uri, values, null, null)
            file.delete()
            uri
        } catch (error: Exception) {
            Log.e(TAG, "publish failed", error)
            resolver.delete(uri, null, null)
            null
        }
    }

    @Suppress("DEPRECATION")
    private fun publishLegacy(file: File, displayName: String): Uri? {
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
            file.delete()
            Uri.fromFile(target)
        } catch (error: Exception) {
            Log.e(TAG, "legacy publish failed", error)
            null
        }
    }
}
