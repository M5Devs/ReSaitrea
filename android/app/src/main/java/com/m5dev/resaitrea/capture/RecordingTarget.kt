// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.ParcelFileDescriptor
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.muxer.Mp4Recorder
import com.m5dev.resaitrea.core.muxer.MuxerBackend
import com.m5dev.resaitrea.core.recovery.JournalEntry
import com.m5dev.resaitrea.core.recovery.RecordingJournal
import java.io.File
import java.io.IOException

/**
 * Where one recording is written.
 *
 * The contract that keeps files playable: [openBackend] hands the muxer a
 * destination, and [complete] is called only after [Mp4Recorder.finish] has run
 * - i.e. after `muxer.stop()` (which writes the `moov`) and `muxer.release()`.
 * Only then may a `ParcelFileDescriptor` be closed and the `MediaStore`
 * `IS_PENDING` flag be cleared. Closing it earlier leaves a truncated file that
 * no player can open.
 */
interface RecordingTarget {
    val displayName: String

    /** Pending `MediaStore` row, when recording into the gallery directly. */
    val pendingUri: Uri?

    /** Working file for targets that record into app storage. */
    val workingFile: File?

    fun openBackend(): MuxerBackend

    /** Finalises the destination and returns the published URI, or null. */
    fun complete(result: Mp4Recorder.Result): Uri?

    /** Throws away the destination after a failure that will not be recovered. */
    fun discard()
}

/**
 * Records straight into `DCIM/ReSaitrea` through a pending `MediaStore` row.
 *
 * This is what the gallery expects: the row exists from the first byte, the app
 * can stream the file through a `ParcelFileDescriptor`, and other apps only see
 * it once `IS_PENDING` drops back to 0.
 */
@androidx.annotation.RequiresApi(Build.VERSION_CODES.Q)
class MediaStoreRecordingTarget(
    private val context: Context,
    override val displayName: String,
    private val startedAtMs: Long,
) : RecordingTarget {

    private val resolver = context.contentResolver
    private val collection = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
    private var descriptor: ParcelFileDescriptor? = null

    override val workingFile: File? get() = null

    override val pendingUri: Uri = resolver.insert(collection, pendingValues())?.also { uri ->
        descriptor = resolver.openFileDescriptor(uri, "rw")
            ?: throw IOException("cannot open $uri for writing")
    } ?: throw IOException("MediaStore refused a pending row")

    override fun openBackend(): MuxerBackend {
        val fd = descriptor?.fileDescriptor ?: throw IOException("descriptor already closed")
        return AndroidMuxerBackend.forDescriptor(fd)
    }

    override fun complete(result: Mp4Recorder.Result): Uri? {
        closeDescriptor()
        if (!result.ok) {
            // Samples were written but the muxer could not finalise: keep the
            // pending row so the repair tool can rebuild it on the next launch.
            if (result.samples > 0) {
                Log.w(TAG, "keeping $pendingUri for repair: ${result.error}")
                return null
            }
            Log.w(TAG, "discarding $pendingUri: ${result.error ?: "no samples"}")
            discard()
            return null
        }
        val cleared = resolver.update(pendingUri, ContentValues().apply {
            put(MediaStore.Video.Media.IS_PENDING, 0)
        }, null, null)
        if (cleared <= 0) {
            Log.w(TAG, "could not clear IS_PENDING on $pendingUri")
        }
        Log.i(TAG, "published $pendingUri (${result.samples} samples, ${result.bytes} bytes)")
        return pendingUri
    }

    override fun discard() {
        closeDescriptor()
        runCatching { resolver.delete(pendingUri, null, null) }
    }

    private fun closeDescriptor() {
        runCatching { descriptor?.close() }.onFailure { error ->
            Log.w(TAG, "closing the descriptor failed", error)
        }
        descriptor = null
    }

    private fun pendingValues() = ContentValues().apply {
        put(MediaStore.Video.Media.DISPLAY_NAME, displayName)
        put(MediaStore.Video.Media.MIME_TYPE, com.m5dev.resaitrea.core.RecordingNaming.MIME_TYPE)
        put(
            MediaStore.Video.Media.RELATIVE_PATH,
            com.m5dev.resaitrea.core.RecordingNaming.relativePath(),
        )
        put(MediaStore.Video.Media.IS_PENDING, 1)
        put(MediaStore.Video.Media.DATE_ADDED, startedAtMs / 1000)
    }

    companion object {
        private const val TAG = "ReSaitreaTarget"
    }
}

/**
 * Records into app storage, then imports the finished file into the gallery.
 *
 * Used before Android 10 and whenever `MediaStore` refuses a row. It is also
 * the safer option for crash recovery: an interrupted take leaves a plain file
 * the repair tool can read without going through the gallery.
 */
class PrivateFileRecordingTarget(
    private val context: Context,
    override val displayName: String,
    private val startedAtMs: Long,
) : RecordingTarget {

    override val pendingUri: Uri? get() = null

    override val workingFile: File = File(
        File(context.filesDir, DIRECTORY).apply { mkdirs() },
        "inprogress-${startedAtMs}.mp4",
    )

    override fun openBackend(): MuxerBackend = AndroidMuxerBackend.forFile(workingFile.absolutePath)

    override fun complete(result: Mp4Recorder.Result): Uri? {
        if (!result.ok) {
            Log.w(TAG, "keeping ${workingFile.name} for recovery: ${result.error ?: "no samples"}")
            return null
        }
        val uri = MediaStoreExport.publish(context, workingFile, displayName)
        if (uri == null) {
            Log.w(TAG, "import failed, keeping ${workingFile.absolutePath}")
        }
        return uri
    }

    override fun discard() {
        runCatching { workingFile.delete() }
    }

    companion object {
        private const val TAG = "ReSaitreaTarget"
        const val DIRECTORY = "recordings"
    }
}

/** Creates the best available target for this device, with a safe fallback. */
object RecordingTargets {
    private const val TAG = "ReSaitreaTarget"

    fun create(context: Context, displayName: String, startedAtMs: Long): RecordingTarget {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            try {
                return MediaStoreRecordingTarget(context, displayName, startedAtMs)
            } catch (error: Exception) {
                Log.w(TAG, "MediaStore target unavailable, recording to app storage", error)
            }
        }
        return PrivateFileRecordingTarget(context, displayName, startedAtMs)
    }
}

/** Journal entries for in-progress recordings, so a crash can be recovered. */
object RecordingJournalStore {
    private const val TAG = "ReSaitreaJournal"

    fun directory(context: Context): File =
        File(context.filesDir, PrivateFileRecordingTarget.DIRECTORY).let { root ->
            File(root, "journal").apply { mkdirs() }
        }

    fun write(context: Context, entry: JournalEntry) {
        runCatching {
            File(directory(context), "${entry.id}.entry").writeText(RecordingJournal.encode(entry))
        }.onFailure { error -> Log.w(TAG, "cannot write the journal entry", error) }
    }

    fun remove(context: Context, id: String) {
        runCatching { File(directory(context), "$id.entry").delete() }
    }

    fun pending(context: Context): List<JournalEntry> {
        val files = directory(context)
            .listFiles { _, name -> name.endsWith(".entry") }
            ?.toList()
            .orEmpty()
        if (files.isEmpty()) return emptyList()
        return files.mapNotNull { file ->
            runCatching {
                RecordingJournal.decode(file.readText().trim())
            }.getOrNull() ?: run {
                // Unreadable journal lines are stale by definition; drop them.
                runCatching { file.delete() }
                null
            }
        }
    }
}
