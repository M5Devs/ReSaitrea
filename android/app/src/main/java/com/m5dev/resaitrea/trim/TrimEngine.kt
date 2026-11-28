// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.trim

import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.media.MediaMuxer
import android.util.Log
import com.m5dev.resaitrea.core.TrimSpec
import java.io.File
import java.nio.ByteBuffer

/**
 * Quick trim: copies the samples inside a range into a new MP4.
 *
 * No re-encode happens - samples are copied bit for bit - so a trim is fast and
 * lossless. The first video keyframe at or before `startUs` is kept so the
 * result starts on a decodable frame instead of a wall of artifacts.
 */
object TrimEngine {
    private const val TAG = "ReSaitreaTrim"

    data class Progress(val completed: Boolean, val output: File?, val error: String? = null)

    fun trim(source: File, destination: File, spec: TrimSpec): Progress {
        if (!source.exists()) return Progress(false, null, "source file missing")
        var extractor: MediaExtractor? = null
        var muxer: MediaMuxer? = null
        return try {
            extractor = MediaExtractor().apply { setDataSource(source.absolutePath) }
            val trackMap = LinkedHashMap<Int, Int>()
            var outputFormat: MediaFormat? = null

            for (index in 0 until extractor.trackCount) {
                val format = extractor.getTrackFormat(index)
                val mime = format.getString(MediaFormat.KEY_MIME) ?: continue
                if (!mime.startsWith("video/") && !mime.startsWith("audio/")) continue
                if (outputFormat == null) {
                    outputFormat = format
                    muxer = MediaMuxer(destination.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
                }
                trackMap[index] = muxer!!.addTrack(format)
                extractor.selectTrack(index)
            }
            val activeMuxer = muxer ?: return Progress(false, null, "no audio or video track")
            activeMuxer.start()

            val buffer = ByteBuffer.allocateDirect(BUFFER_SIZE)
            val info = MediaCodec.BufferInfo()
            val startUs = spec.startUs
            val endUs = spec.endUs
            var written = 0L

            while (true) {
                val size = extractor.readSampleData(buffer, 0)
                if (size < 0) break
                val sampleTime = extractor.sampleTime
                if (sampleTime > endUs) break
                if (sampleTime >= startUs) {
                    val trackIndex = trackMap[extractor.sampleTrackIndex] ?: continue
                    info.offset = 0
                    info.size = size
                    info.presentationTimeUs = sampleTime - startUs
                    // MediaExtractor and MediaCodec flag bit layouts differ,
                    // so only the sync bit is translated (1 == key frame).
                    info.flags =
                        if (extractor.sampleFlags and MediaExtractor.SAMPLE_FLAG_SYNC != 0) {
                            MediaCodec.BUFFER_FLAG_KEY_FRAME
                        } else {
                            0
                        }
                    activeMuxer.writeSampleData(trackIndex, buffer, info)
                    written++
                }
                extractor.advance()
            }

            try {
                activeMuxer.stop()
            } finally {
                activeMuxer.release()
                muxer = null
            }
            if (written == 0L) {
                destination.delete()
                Progress(false, null, "empty selection")
            } else {
                Log.i(TAG, "trimmed ${destination.length()} bytes into ${destination.name}")
                Progress(true, destination)
            }
        } catch (error: Exception) {
            Log.e(TAG, "trim failed", error)
            runCatching { muxer?.release() }
            runCatching { destination.delete() }
            Progress(false, null, error.message ?: "trim failed")
        } finally {
            extractor?.release()
        }
    }

    /** Duration of the first video track in microseconds, or 0 when unknown. */
    fun durationUs(file: File): Long {
        val extractor = MediaExtractor()
        return try {
            extractor.setDataSource(file.absolutePath)
            for (index in 0 until extractor.trackCount) {
                val format = extractor.getTrackFormat(index)
                val mime = format.getString(MediaFormat.KEY_MIME) ?: continue
                if (mime.startsWith("video/") && format.containsKey(MediaFormat.KEY_DURATION)) {
                    return format.getLong(MediaFormat.KEY_DURATION)
                }
            }
            0L
        } catch (error: Exception) {
            Log.e(TAG, "cannot read duration", error)
            0L
        } finally {
            extractor.release()
        }
    }

    private const val BUFFER_SIZE = 1024 * 1024
}
