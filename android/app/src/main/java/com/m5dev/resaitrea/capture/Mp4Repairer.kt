// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.capture

import android.content.Context
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaMuxer
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.MediaStore
import android.util.Log
import com.m5dev.resaitrea.core.repair.Mp4RepairPlanner
import com.m5dev.resaitrea.core.repair.RepairPlan
import com.m5dev.resaitrea.core.repair.SeekableSource
import java.io.File
import java.io.FileInputStream
import java.nio.ByteBuffer
import java.nio.channels.FileChannel

/** What a repair attempt produced. */
data class RepairOutcome(
    val ok: Boolean,
    val uri: Uri? = null,
    val displayName: String? = null,
    val frames: Int = 0,
    val durationUs: Long = 0L,
    val method: String? = null,
    val warnings: List<String> = emptyList(),
    val error: String? = null,
)

/**
 * Rebuilds a playable MP4 from a recording whose muxer never finished.
 *
 * Two strategies, cheapest first:
 *
 *  1. `MediaExtractor` can still read the container (the sample tables survived,
 *     the tail is damaged): copy every sample it reports, which keeps the
 *     original timing and both tracks.
 *  2. The container is unusable (no `moov` at all): the pure-Kotlin planner
 *     rebuilds access units from the `mdat`, and the recovered video is muxed
 *     into a fresh file with synthesised timestamps.
 */
object Mp4Repairer {
    private const val TAG = "ReSaitreaRepair"
    private const val BUFFER_SIZE = 1024 * 1024

    fun repair(context: Context, uri: Uri, assumedFps: Int = 30): RepairOutcome {
        val name = displayNameFor(context, uri)
        val temp = File(context.cacheDir, "repair-${System.currentTimeMillis()}.mp4")
        val fromExtractor = runCatching { remuxWithExtractor(context, uri, temp) }
            .getOrElse { error ->
                Log.w(TAG, "extractor remux failed", error)
                null
            }
        if (fromExtractor != null && fromExtractor.frames > 0) {
            return publish(context, temp, name, fromExtractor, "extractor")
        }
        temp.delete()
        return repairFromMdat(context, uri, name, assumedFps)
    }

    /** Repairs an in-progress working file left behind by a crash. */
    fun repairFile(context: Context, file: File, displayName: String, assumedFps: Int = 30): RepairOutcome {
        val temp = File(context.cacheDir, "repair-${System.currentTimeMillis()}.mp4")
        return try {
            val plan = FileSeekableSource(file).use { source ->
                Mp4RepairPlanner.plan(source, assumedFps)
            }.getOrElse { error ->
                return RepairOutcome(false, error = error.message ?: "unreadable recording")
            }
            val frames = writePlan(plan, FileSeekableSource(file), temp)
            if (frames <= 0) {
                temp.delete()
                RepairOutcome(false, error = "no frames could be rebuilt")
            } else {
                publish(
                    context,
                    temp,
                    displayName,
                    Attempt(frames, plan.durationUs),
                    "mdat-scan",
                    plan.warnings,
                )
            }
        } catch (error: Exception) {
            Log.e(TAG, "repair of ${file.name} failed", error)
            temp.delete()
            RepairOutcome(false, error = error.message ?: "repair failed")
        }
    }

    /** Recovers a pending `MediaStore` row whose recording never finalised. */
    fun repairPending(context: Context, uri: Uri, displayName: String, assumedFps: Int = 30): RepairOutcome {
        val outcome = repair(context, uri, assumedFps)
        if (outcome.ok) {
            runCatching { context.contentResolver.delete(uri, null, null) }
                .onFailure { Log.w(TAG, "could not remove the pending row $uri", it) }
        }
        return outcome.copy(displayName = outcome.displayName ?: displayName)
    }

    private fun repairFromMdat(
        context: Context,
        uri: Uri,
        name: String,
        assumedFps: Int,
    ): RepairOutcome = try {
        val temp = File(context.cacheDir, "repair-${System.currentTimeMillis()}.mp4")
        val descriptor = context.contentResolver.openFileDescriptor(uri, "r")
            ?: return RepairOutcome(false, error = "cannot open the recording")
        val source = DescriptorSeekableSource(descriptor)
        val plan = try {
            Mp4RepairPlanner.plan(source, assumedFps).getOrElse { error ->
                return RepairOutcome(false, error = error.message ?: "unreadable recording")
            }
        } catch (error: Exception) {
            return RepairOutcome(false, error = error.message ?: "unreadable recording")
        }
        val frames = try {
            writePlan(plan, source, temp)
        } finally {
            source.close()
        }
        if (frames <= 0) {
            temp.delete()
            RepairOutcome(false, error = "no frames could be rebuilt")
        } else {
            publish(context, temp, name, Attempt(frames, plan.durationUs), "mdat-scan", plan.warnings)
        }
    } catch (error: Exception) {
        Log.e(TAG, "mdat repair failed", error)
        RepairOutcome(false, error = error.message ?: "repair failed")
    }

    /** Writes the recovered samples; returns the sample count. */
    private fun writePlan(plan: RepairPlan, source: SeekableSource, destination: File): Int {
        val muxer = MediaMuxer(destination.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        var started = false
        return try {
            val track = muxer.addTrack(plan.video.toMediaFormat())
            muxer.start()
            started = true
            val info = MediaCodec.BufferInfo()
            var written = 0
            for (sample in plan.samples) {
                val payload = sample.bytes ?: source.read(sample.sourceOffset, sample.size)
                if (payload.size < sample.size) continue
                val buffer = ByteBuffer.wrap(payload)
                info.set(
                    0,
                    sample.size,
                    sample.ptsUs,
                    if (sample.keyframe) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0,
                )
                muxer.writeSampleData(track, buffer, info)
                written++
            }
            written
        } finally {
            if (started) runCatching { muxer.stop() }
            runCatching { muxer.release() }
        }
    }

    /** Copies every sample the extractor can still decode. */
    private fun remuxWithExtractor(context: Context, uri: Uri, destination: File): Attempt? {
        val extractor = MediaExtractor()
        val descriptor = context.contentResolver.openFileDescriptor(uri, "r")
        var muxer: MediaMuxer? = null
        return try {
            if (descriptor != null) {
                extractor.setDataSource(descriptor.fileDescriptor)
            } else {
                extractor.setDataSource(context, uri, null)
            }
            if (extractor.trackCount == 0) return null
            muxer = MediaMuxer(destination.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
            val trackMap = LinkedHashMap<Int, Int>()
            for (index in 0 until extractor.trackCount) {
                val format = extractor.getTrackFormat(index)
                val mime = format.getString(android.media.MediaFormat.KEY_MIME) ?: continue
                if (!mime.startsWith("video/") && !mime.startsWith("audio/")) continue
                trackMap[index] = muxer.addTrack(format)
                extractor.selectTrack(index)
            }
            if (trackMap.isEmpty()) return null
            muxer.start()
            val buffer = ByteBuffer.allocateDirect(BUFFER_SIZE)
            val info = MediaCodec.BufferInfo()
            var written = 0
            var durationUs = 0L
            while (true) {
                val size = extractor.readSampleData(buffer, 0)
                if (size < 0) break
                val track = trackMap[extractor.sampleTrackIndex]
                if (track != null) {
                    info.set(
                        0,
                        size,
                        extractor.sampleTime.coerceAtLeast(0L),
                        if (extractor.sampleFlags and MediaExtractor.SAMPLE_FLAG_SYNC != 0) {
                            MediaCodec.BUFFER_FLAG_KEY_FRAME
                        } else {
                            0
                        },
                    )
                    runCatching { muxer.writeSampleData(track, buffer, info) }
                        .onSuccess {
                            written++
                            durationUs = maxOf(durationUs, extractor.sampleTime)
                        }
                }
                extractor.advance()
            }
            runCatching { muxer.stop() }
            runCatching { muxer.release() }
            muxer = null
            Attempt(written, durationUs)
        } finally {
            runCatching { muxer?.release() }
            extractor.release()
            runCatching { descriptor?.close() }
        }
    }

    private fun publish(
        context: Context,
        temp: File,
        displayName: String,
        attempt: Attempt,
        method: String,
        warnings: List<String> = emptyList(),
    ): RepairOutcome {
        val uri = MediaStoreExport.publish(context, temp, displayName)
        if (uri == null) {
            return RepairOutcome(false, error = "could not save the repaired video")
        }
        Log.i(TAG, "repaired $displayName via $method: ${attempt.frames} samples")
        return RepairOutcome(
            ok = true,
            uri = uri,
            displayName = displayName,
            frames = attempt.frames,
            durationUs = attempt.durationUs,
            method = method,
            warnings = warnings,
        )
    }

    private fun displayNameFor(context: Context, uri: Uri): String {
        val queried = runCatching {
            context.contentResolver.query(
                uri,
                arrayOf(MediaStore.Video.Media.DISPLAY_NAME),
                null,
                null,
                null,
            )?.use { cursor ->
                if (cursor.moveToFirst()) cursor.getString(0) else null
            }
        }.getOrNull()
        return queried ?: "recovered-${System.currentTimeMillis()}.mp4"
    }

    private data class Attempt(val frames: Int, val durationUs: Long)

    /** `content://` sources: a real descriptor supports positional reads. */
    private class DescriptorSeekableSource(
        private val descriptor: ParcelFileDescriptor,
    ) : SeekableSource {
        private val stream = FileInputStream(descriptor.fileDescriptor)
        private val channel: FileChannel = stream.channel

        override val length: Long get() = channel.size()

        override fun read(offset: Long, size: Int): ByteArray {
            if (size <= 0 || offset >= length) return ByteArray(0)
            val count = size.coerceAtMost((length - offset).toInt())
            val buffer = ByteBuffer.allocate(count)
            var read = 0
            while (read < count) {
                val result = channel.read(buffer, offset + read)
                if (result <= 0) break
                read += result
            }
            return buffer.array().copyOf(read)
        }

        override fun close() {
            runCatching { stream.close() }
            runCatching { descriptor.close() }
        }
    }

    private class FileSeekableSource(private val file: File) : SeekableSource {
        private val stream = FileInputStream(file)
        private val channel: FileChannel = stream.channel

        override val length: Long get() = channel.size()

        override fun read(offset: Long, size: Int): ByteArray {
            if (size <= 0 || offset >= length) return ByteArray(0)
            val count = size.coerceAtMost((length - offset).toInt())
            val buffer = ByteBuffer.allocate(count)
            var read = 0
            while (read < count) {
                val result = channel.read(buffer, offset + read)
                if (result <= 0) break
                read += result
            }
            return buffer.array().copyOf(read)
        }

        override fun close() {
            runCatching { stream.close() }
        }
    }
}
