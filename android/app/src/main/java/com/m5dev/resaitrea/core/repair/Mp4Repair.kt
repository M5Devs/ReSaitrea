// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core.repair

import com.m5dev.resaitrea.core.muxer.TrackFormat
import java.io.ByteArrayOutputStream

/**
 * Random-access view over the damaged file.
 *
 * Repair has to work on recordings of any size and on `content://` URIs, so it
 * never loads the file: it reads box headers and sample ranges by offset.
 */
interface SeekableSource : AutoCloseable {
    val length: Long
    fun read(offset: Long, size: Int): ByteArray
}

class ByteArraySource(private val bytes: ByteArray) : SeekableSource {
    override val length: Long get() = bytes.size.toLong()

    override fun read(offset: Long, size: Int): ByteArray {
        if (offset < 0 || offset >= bytes.size) return ByteArray(0)
        val start = offset.toInt()
        val end = (start + size).coerceAtMost(bytes.size)
        return bytes.copyOfRange(start, end)
    }

    override fun close() = Unit
}

/** An ISO base media file box: `size(4) type(4) [largesize(8)] payload`. */
data class Mp4Box(val type: String, val offset: Long, val size: Long, val headerSize: Int) {
    val payloadOffset: Long get() = offset + headerSize
    val payloadSize: Long get() = (size - headerSize).coerceAtLeast(0)
    val end: Long get() = offset + size
}

object Mp4Boxes {
    /** A malformed file must not make the scanner walk forever. */
    private const val MAX_BOXES = 256

    fun read(source: SeekableSource, offset: Long, limit: Long): List<Mp4Box> {
        val boxes = ArrayList<Mp4Box>()
        var cursor = offset
        val end = (offset + limit).coerceAtMost(source.length)
        while (cursor + 8 <= end && boxes.size < MAX_BOXES) {
            val header = source.read(cursor, 16)
            if (header.size < 8) break
            val size32 = readUInt32(header, 0)
            val type = String(header, 4, 4, Charsets.US_ASCII)
            if (type.any { it.code !in 0x20..0x7E }) break
            var headerSize = 8
            var size = size32
            if (size32 == 1L) {
                if (header.size < 16) break
                size = readLong(header, 8)
                headerSize = 16
            } else if (size32 == 0L) {
                size = end - cursor
            }
            if (size < headerSize) break
            val clamped = if (cursor + size > end) end - cursor else size
            boxes.add(Mp4Box(type, cursor, clamped, headerSize))
            cursor += clamped
        }
        return boxes
    }

    fun find(source: SeekableSource, parent: Mp4Box, type: String): Mp4Box? =
        read(source, parent.payloadOffset, parent.payloadSize).firstOrNull { it.type == type }

    /** Follows a container path such as `moov/trak/mdia/minf/stbl`. */
    fun path(source: SeekableSource, type: String, vararg children: String): Mp4Box? {
        var current = read(source, 0, source.length).firstOrNull { it.type == type } ?: return null
        for (child in children) {
            current = find(source, current, child) ?: return null
        }
        return current
    }

    private fun readUInt32(data: ByteArray, offset: Int): Long =
        ((data[offset].toLong() and 0xFF) shl 24) or
            ((data[offset + 1].toLong() and 0xFF) shl 16) or
            ((data[offset + 2].toLong() and 0xFF) shl 8) or
            (data[offset + 3].toLong() and 0xFF)

    private fun readLong(data: ByteArray, offset: Int): Long =
        (readUInt32(data, offset) shl 32) or readUInt32(data, offset + 4)
}

/** One decodable video access unit, ready to be muxed as an AVCC sample. */
data class RepairSample(
    /** Offset in the source of the AVCC payload, when it can be reused as-is. */
    val sourceOffset: Long,
    val size: Int,
    val ptsUs: Long,
    val keyframe: Boolean,
    /** Set when the sample had to be re-framed (Annex-B input). */
    val bytes: ByteArray? = null,
)

/** Everything the repair writer needs; produced without touching Android APIs. */
data class RepairPlan(
    val video: TrackFormat,
    val samples: List<RepairSample>,
    val assumedFps: Int,
    val framing: Framing,
    val warnings: List<String>,
) {
    val durationUs: Long get() = samples.lastOrNull()?.ptsUs ?: 0L
}

enum class Framing { AVCC, ANNEX_B }

/** What the scanner recovered from a raw `mdat` payload. */
data class MdatScan(
    val samples: List<RepairSample>,
    val sps: ByteArray?,
    val pps: ByteArray?,
    val framing: Framing,
    val truncated: Boolean,
)

/**
 * Rebuilds a playable MP4 from what a crash leaves behind.
 *
 * When a recording process dies before `MediaMuxer.stop()`, the file has
 * `ftyp` and `mdat` but no `moov`: the samples are all there, in AVCC form, but
 * nothing says how long the frames are, what codec they use, or where each
 * sample starts. The `mdat` itself is still self-describing enough to recover:
 * AVCC NAL units are length-prefixed, and every NAL unit carries its own type,
 * so access units can be re-grouped, SPS/PPS recovered and timestamps assumed
 * from a nominal frame rate.
 */
object MdatScanner {
    /** Frames per second assumed when the file has no timing information. */
    const val DEFAULT_FPS = 30

    /** Annex-B re-framing copies samples; refuse absurd payloads instead. */
    private const val MAX_INLINE_BYTES = 512L * 1024L * 1024L

    /**
     * The scanner needs the `mdat` in memory. Above this the app is more likely
     * to be killed than to succeed, so the user gets an error instead.
     */
    const val MAX_SCAN_BYTES = 768L * 1024L * 1024L

    fun scan(source: SeekableSource, mdat: Mp4Box, lengthSize: Int = 4): MdatScan {
        val payloadSize = mdat.payloadSize.coerceAtMost(source.length - mdat.payloadOffset)
        if (payloadSize > MAX_SCAN_BYTES) {
            return MdatScan(emptyList(), null, null, Framing.AVCC, truncated = false)
        }
        val payload = source.read(mdat.payloadOffset, payloadSize.toInt().coerceAtLeast(0))
        if (payload.isEmpty()) {
            return MdatScan(emptyList(), null, null, Framing.AVCC, truncated = false)
        }
        // Start-code prefixed data must be classified before the AVCC walk: the
        // first four bytes of `00 00 00 01` read as a plausible 1-byte NAL and
        // would otherwise produce a garbage "AVCC" scan with no SPS.
        if (AnnexB.looksAnnexB(payload)) {
            val annexB = AnnexB.scan(payload)
            if (annexB.samples.isNotEmpty()) return annexB
        }
        val avcc = scanAvcc(payload, lengthSize)
        if (avcc.samples.isNotEmpty()) return avcc
        if (payload.size <= MAX_INLINE_BYTES) return AnnexB.scan(payload)
        return avcc
    }

    /** Walks `[length][NAL]` units and groups them into access units. */
    private fun scanAvcc(payload: ByteArray, lengthSize: Int): MdatScan {
        val builder = AccessUnitBuilder(framing = Framing.AVCC, sourceBase = 0L)
        var position = 0
        while (position + lengthSize <= payload.size) {
            var length = 0L
            for (index in 0 until lengthSize) {
                length = (length shl 8) or (payload[position + index].toLong() and 0xFF)
            }
            if (length < 2L || position + lengthSize + length > payload.size) {
                return builder.finish(truncated = position < payload.size)
            }
            val headerIndex = position + lengthSize
            val header = payload[headerIndex].toInt() and 0xFF
            if (header and 0x80 != 0) {
                // forbidden_zero_bit set: this is not an AVCC stream.
                return builder.finish(truncated = position < payload.size)
            }
            val nalType = header and 0x1F
            builder.add(
                nalType = nalType,
                nal = payload,
                nalOffset = headerIndex,
                nalSize = length.toInt(),
                prefixStart = position,
            )
            position = headerIndex + length.toInt()
        }
        return builder.finish(truncated = position < payload.size)
    }

    /** Groups NAL units into access units and records their byte ranges. */
    private class AccessUnitBuilder(
        private val framing: Framing,
        private val sourceBase: Long,
    ) {
        private val samples = ArrayList<RepairSample>()
        private var auStart = -1
        private var auEnd = -1
        private var auHasVcl = false
        private var auKeyframe = false
        private var sps: ByteArray? = null
        private var pps: ByteArray? = null
        private var copy: ByteArrayOutputStream? = null

        fun add(nalType: Int, nal: ByteArray, nalOffset: Int, nalSize: Int, prefixStart: Int) {
            val vcl = nalType in 1..5
            val startsNewAccessUnit = vcl && auHasVcl &&
                firstMbInSlice(nal, nalOffset, nalSize) == 0
            if (startsNewAccessUnit) flush()
            if (auStart < 0) auStart = prefixStart
            auEnd = nalOffset + nalSize
            if (vcl) auHasVcl = true
            if (nalType == 5) auKeyframe = true
            when (nalType) {
                7 -> if (sps == null) sps = nal.copyOfRange(nalOffset, nalOffset + nalSize)
                8 -> if (pps == null) pps = nal.copyOfRange(nalOffset, nalOffset + nalSize)
            }
            if (framing == Framing.ANNEX_B) {
                val buffer = copy ?: ByteArrayOutputStream().also { copy = it }
                writeLength(buffer, nalSize)
                buffer.write(nal, nalOffset, nalSize)
            }
        }

        fun finish(truncated: Boolean): MdatScan {
            flush()
            return MdatScan(samples, sps, pps, framing, truncated)
        }

        private fun flush() {
            if (auStart >= 0 && auEnd > auStart && auHasVcl) {
                samples.add(
                    RepairSample(
                        sourceOffset = sourceBase + auStart,
                        size = auEnd - auStart,
                        ptsUs = 0L,
                        keyframe = auKeyframe,
                        bytes = copy?.toByteArray(),
                    ),
                )
            }
            copy?.reset()
            auStart = -1
            auEnd = -1
            auHasVcl = false
            auKeyframe = false
        }
    }

    /**
     * `first_mb_in_slice` is the first `ue(v)` of a slice header: zero marks the
     * first slice of a picture, which is where a new access unit begins when
     * the encoder emits no access-unit delimiter.
     */
    fun firstMbInSlice(nal: ByteArray, offset: Int, size: Int): Int {
        if (size < 2 || offset + 1 >= nal.size) return -1
        return runCatching { BitReader(stripEmulation(nal, offset + 1, size - 1)).ue() }
            .getOrDefault(-1)
    }

    private fun writeLength(buffer: ByteArrayOutputStream, length: Int) {
        buffer.write((length ushr 24) and 0xFF)
        buffer.write((length ushr 16) and 0xFF)
        buffer.write((length ushr 8) and 0xFF)
        buffer.write(length and 0xFF)
    }
}

/** Annex-B (`00 00 01`) payloads, re-framed into AVCC samples. */
internal object AnnexB {
    fun looksAnnexB(payload: ByteArray): Boolean {
        if (payload.size < 4) return false
        return payload[0].toInt() == 0 && payload[1].toInt() == 0 &&
            (payload[2].toInt() == 1 || (payload[2].toInt() == 0 && payload[3].toInt() == 1))
    }

    fun scan(payload: ByteArray): MdatScan {
        val samples = ArrayList<RepairSample>()
        var sps: ByteArray? = null
        var pps: ByteArray? = null
        var au = ByteArrayOutputStream()
        var auHasVcl = false
        var auKeyframe = false

        fun flush() {
            if (auHasVcl && au.size() > 0) {
                val bytes = au.toByteArray()
                samples.add(
                    RepairSample(
                        sourceOffset = 0L,
                        size = bytes.size,
                        ptsUs = 0L,
                        keyframe = auKeyframe,
                        bytes = bytes,
                    ),
                )
            }
            au = ByteArrayOutputStream()
            auHasVcl = false
            auKeyframe = false
        }

        var index = 0
        while (index < payload.size) {
            val code = findStartCode(payload, index) ?: break
            val nalStart = code.first + code.second
            val nalEnd = findStartCode(payload, nalStart)?.first ?: payload.size
            if (nalEnd <= nalStart) break
            val nalType = (payload[nalStart].toInt() and 0xFF) and 0x1F
            val vcl = nalType in 1..5
            if (vcl && auHasVcl &&
                MdatScanner.firstMbInSlice(payload, nalStart, nalEnd - nalStart) == 0
            ) {
                flush()
            }
            if (nalType == 7 && sps == null) sps = payload.copyOfRange(nalStart, nalEnd)
            if (nalType == 8 && pps == null) pps = payload.copyOfRange(nalStart, nalEnd)
            if (vcl) auHasVcl = true
            if (nalType == 5) auKeyframe = true
            val length = nalEnd - nalStart
            au.write((length ushr 24) and 0xFF)
            au.write((length ushr 16) and 0xFF)
            au.write((length ushr 8) and 0xFF)
            au.write(length and 0xFF)
            au.write(payload, nalStart, length)
            index = nalEnd
        }
        flush()
        return MdatScan(samples, sps, pps, Framing.ANNEX_B, truncated = false)
    }

    /**
     * Locates the next start code at or after [from].
     *
     * Returns its offset and its length (3 or 4 bytes), because the NAL unit
     * ends *at* the next start code - reporting the byte after the code would
     * fold four bytes of the following NAL into this one.
     */
    private fun findStartCode(payload: ByteArray, from: Int): Pair<Int, Int>? {
        var index = from
        while (index + 3 <= payload.size) {
            if (payload[index].toInt() == 0 && payload[index + 1].toInt() == 0) {
                if (index + 2 < payload.size && payload[index + 2].toInt() == 1) {
                    return index to 3
                }
                if (index + 3 < payload.size && payload[index + 2].toInt() == 0 &&
                    payload[index + 3].toInt() == 1
                ) {
                    return index to 4
                }
            }
            index++
        }
        return null
    }
}

/** Removes H.264 emulation-prevention bytes from a NAL unit payload. */
fun stripEmulation(data: ByteArray, offset: Int, size: Int): ByteArray {
    val out = ByteArrayOutputStream(size)
    var zeros = 0
    var index = offset
    val end = (offset + size).coerceAtMost(data.size)
    while (index < end) {
        val byte = data[index].toInt() and 0xFF
        if (zeros >= 2 && byte == 0x03 && index + 1 < end) {
            zeros = 0
            index++
            continue
        }
        out.write(byte)
        zeros = if (byte == 0) zeros + 1 else 0
        index++
    }
    return out.toByteArray()
}

/** MSB-first bit reader for SPS parsing. */
internal class BitReader(private val data: ByteArray) {
    private var bit = 0

    fun u(count: Int): Int {
        var value = 0
        repeat(count) {
            val byteIndex = bit / 8
            if (byteIndex >= data.size) return -1
            val current = (data[byteIndex].toInt() shr (7 - (bit % 8))) and 1
            value = (value shl 1) or current
            bit++
        }
        return value
    }

    fun ue(): Int {
        var leadingZeros = 0
        while (true) {
            val value = u(1)
            if (value < 0) return -1
            if (value == 1) break
            leadingZeros++
            if (leadingZeros > 32) return -1
        }
        if (leadingZeros == 0) return 0
        val suffix = u(leadingZeros)
        if (suffix < 0) return -1
        return (1 shl leadingZeros) - 1 + suffix
    }

    fun se(): Int {
        val value = ue()
        if (value < 0) return -1
        return if (value % 2 == 0) -(value / 2) else (value + 1) / 2
    }
}

/** Dimensions and profile recovered from an H.264 sequence parameter set. */
data class SpsInfo(val width: Int, val height: Int, val profile: Int, val level: Int)

object SpsParser {
    private val CHROMA_PROFILES = setOf(
        100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135,
    )

    fun parse(nal: ByteArray, offset: Int = 0, size: Int = nal.size - offset): SpsInfo? {
        if (size < 5 || offset >= nal.size) return null
        if ((nal[offset].toInt() and 0x1F) != 7) return null
        val body = stripEmulation(nal, offset + 1, size - 1)
        val reader = BitReader(body)
        val profile = reader.u(8)
        reader.u(8) // constraint flags
        val level = reader.u(8)
        if (profile < 0 || level < 0) return null
        reader.ue() // seq_parameter_set_id
        var chromaFormat = 1
        if (profile in CHROMA_PROFILES) {
            chromaFormat = reader.ue()
            if (chromaFormat == 3) reader.u(1) // separate_colour_plane_flag
            reader.ue() // bit_depth_luma_minus8
            reader.ue() // bit_depth_chroma_minus8
            reader.u(1) // qpprime_y_zero_transform_bypass_flag
            if (reader.u(1) == 1) {
                val lists = if (chromaFormat != 3) 8 else 12
                for (index in 0 until lists) {
                    if (reader.u(1) == 1) skipScalingList(reader, if (index < 6) 16 else 64)
                }
            }
        }
        reader.ue() // log2_max_frame_num_minus4
        when (reader.ue()) {
            0 -> reader.ue() // log2_max_pic_order_cnt_lsb_minus4
            1 -> {
                reader.u(1) // delta_pic_order_always_zero_flag
                reader.se() // offset_for_non_ref_pic
                reader.se() // offset_for_top_to_bottom_field
                val cycle = reader.ue()
                if (cycle < 0) return null
                repeat(cycle) { reader.se() }
            }
        }
        reader.ue() // max_num_ref_frames
        reader.u(1) // gaps_in_frame_num_value_allowed_flag
        val widthMbs = reader.ue() + 1
        val heightMapUnits = reader.ue() + 1
        val frameMbsOnly = reader.u(1)
        if (frameMbsOnly < 0) return null
        if (frameMbsOnly == 0) reader.u(1) // mb_adaptive_frame_field_flag
        reader.u(1) // direct_8x8_inference_flag
        var cropLeft = 0
        var cropRight = 0
        var cropTop = 0
        var cropBottom = 0
        if (reader.u(1) == 1) {
            cropLeft = reader.ue()
            cropRight = reader.ue()
            cropTop = reader.ue()
            cropBottom = reader.ue()
        }
        if (widthMbs <= 0 || heightMapUnits <= 0) return null
        val subWidth = if (chromaFormat == 3) 1 else 2
        val subHeight = when (chromaFormat) {
            1 -> 2
            2 -> 1
            else -> 1
        }
        val frameHeightInMbs = (2 - frameMbsOnly) * heightMapUnits
        val width = widthMbs * 16 - (cropLeft + cropRight) * subWidth
        val height = frameHeightInMbs * 16 - (cropTop + cropBottom) * subHeight * (2 - frameMbsOnly)
        if (width <= 0 || height <= 0) return null
        return SpsInfo(width, height, profile, level)
    }

    private fun skipScalingList(reader: BitReader, size: Int) {
        var lastScale = 8
        var nextScale = 8
        repeat(size) {
            if (nextScale != 0) {
                val delta = reader.se()
                nextScale = (lastScale + delta + 256) % 256
            }
            lastScale = if (nextScale == 0) lastScale else nextScale
        }
    }
}

/** The `avcC` record: NAL length size plus the SPS/PPS a decoder needs. */
data class AvcConfig(
    val lengthSize: Int,
    val sps: ByteArray?,
    val pps: ByteArray?,
) {
    companion object {
        fun parse(record: ByteArray): AvcConfig? {
            if (record.size < 7 || (record[0].toInt() and 0xFF) != 1) return null
            val lengthSize = (record[4].toInt() and 0x03) + 1
            var cursor = 5
            val spsCount = record[cursor].toInt() and 0x1F
            cursor++
            var sps: ByteArray? = null
            repeat(spsCount) {
                val length = readLength(record, cursor) ?: return AvcConfig(lengthSize, sps, null)
                cursor += 2
                if (cursor + length > record.size) return AvcConfig(lengthSize, sps, null)
                if (sps == null) sps = record.copyOfRange(cursor, cursor + length)
                cursor += length
            }
            if (cursor >= record.size) return AvcConfig(lengthSize, sps, null)
            val ppsCount = record[cursor].toInt() and 0xFF
            cursor++
            var pps: ByteArray? = null
            repeat(ppsCount) {
                val length = readLength(record, cursor) ?: return AvcConfig(lengthSize, sps, pps)
                cursor += 2
                if (cursor + length > record.size) return AvcConfig(lengthSize, sps, pps)
                if (pps == null) pps = record.copyOfRange(cursor, cursor + length)
                cursor += length
            }
            return AvcConfig(lengthSize, sps, pps)
        }

        private fun readLength(record: ByteArray, cursor: Int): Int? {
            if (cursor + 2 > record.size) return null
            return ((record[cursor].toInt() and 0xFF) shl 8) or
                (record[cursor + 1].toInt() and 0xFF)
        }
    }
}

/**
 * Turns a damaged file into a [RepairPlan].
 *
 * The `avcC` record from a surviving `moov` is preferred, because it carries the
 * exact SPS/PPS the encoder used; otherwise the bitstream's own SPS/PPS are
 * used. Timestamps cannot be recovered (the sample table is what was lost), so
 * evenly spaced ones at [assumedFps] are synthesised.
 */
object Mp4RepairPlanner {
    fun plan(
        source: SeekableSource,
        assumedFps: Int = MdatScanner.DEFAULT_FPS,
    ): Result<RepairPlan> {
        if (source.length < 8) return Result.failure(IllegalArgumentException("file too short"))
        val topLevel = Mp4Boxes.read(source, 0, source.length)
        val mdat = topLevel.firstOrNull { it.type == "mdat" }
            ?: return Result.failure(IllegalArgumentException("no mdat: nothing was recorded"))
        val moov = topLevel.firstOrNull { it.type == "moov" }
        val avcConfig = moov?.let { readAvcConfig(source, it) }
        val lengthSize = avcConfig?.lengthSize ?: 4

        val scan = MdatScanner.scan(source, mdat, lengthSize)
        if (scan.samples.isEmpty()) {
            val tooLarge = mdat.payloadSize > MdatScanner.MAX_SCAN_BYTES
            return Result.failure(
                IllegalArgumentException(
                    if (tooLarge) {
                        "recording too large to rebuild on the device"
                    } else {
                        "no H.264 samples in the mdat"
                    },
                ),
            )
        }
        val sps = avcConfig?.sps ?: scan.sps
        val pps = avcConfig?.pps ?: scan.pps
        if (sps == null || pps == null) {
            return Result.failure(
                IllegalArgumentException("no SPS/PPS: the stream cannot be decoded"),
            )
        }
        val info = SpsParser.parse(sps)
            ?: return Result.failure(IllegalArgumentException("unreadable SPS"))
        val fps = assumedFps.coerceIn(1, 240)
        val samples = scan.samples.mapIndexed { index, sample ->
            sample.copy(ptsUs = index * 1_000_000L / fps)
        }
        val warnings = buildList {
            if (moov == null) {
                add("no moov atom: timestamps assumed at ${fps}fps, audio not recoverable")
            } else {
                add("rebuilt from the mdat: audio was not recovered")
            }
            if (scan.truncated) add("the file ends mid-sample; the last frames are missing")
            if (scan.framing == Framing.ANNEX_B) add("Annex-B samples were re-framed as AVCC")
        }
        return Result.success(
            RepairPlan(
                video = TrackFormat(
                    mime = "video/avc",
                    width = info.width,
                    height = info.height,
                    csd0 = sps,
                    csd1 = pps,
                    frameRate = fps,
                ),
                samples = samples,
                assumedFps = fps,
                framing = scan.framing,
                warnings = warnings,
            ),
        )
    }

    private fun readAvcConfig(source: SeekableSource, moov: Mp4Box): AvcConfig? = runCatching {
        val stsd = Mp4Boxes.path(source, "moov", "trak", "mdia", "minf", "stbl", "stsd")
            ?: return null
        val entries = Mp4Boxes.read(source, stsd.payloadOffset + 8, stsd.payloadSize - 8)
        val entry = entries.firstOrNull { it.type == "avc1" || it.type == "avc3" } ?: return null
        val avcC = Mp4Boxes.read(source, entry.payloadOffset + 78, entry.payloadSize - 78)
            .firstOrNull { it.type == "avcC" } ?: return null
        AvcConfig.parse(source.read(avcC.payloadOffset, avcC.payloadSize.toInt()))
    }.getOrNull()
}
