// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import java.io.ByteArrayOutputStream

/**
 * Builds the MP4 fixtures the repair tests need.
 *
 * Real recordings cannot be checked in, and the interesting case - a file the
 * muxer never finalised - is exactly the one a healthy encoder will not produce.
 * These helpers write the same shape MediaMuxer leaves after a crash: an `ftyp`
 * box, an `mdat` full of AVCC samples, and no `moov`.
 */
internal object TestMp4 {
    const val WIDTH = 1280
    const val HEIGHT = 720

    /** SPS for [WIDTH]x[HEIGHT], baseline profile, no cropping, no VUI. */
    fun sps(): ByteArray {
        val writer = BitWriter()
        writer.u(8, 0x67) // forbidden=0, nal_ref_idc=3, nal_unit_type=7
        writer.u(8, 66) // profile_idc: baseline
        writer.u(8, 0) // constraint flags
        writer.u(8, 30) // level_idc
        writer.ue(0) // seq_parameter_set_id
        writer.ue(0) // log2_max_frame_num_minus4
        writer.ue(2) // pic_order_cnt_type = 2 (no extra fields)
        writer.ue(1) // max_num_ref_frames
        writer.u(1, 0) // gaps_in_frame_num_value_allowed_flag
        writer.ue(WIDTH / 16 - 1) // pic_width_in_mbs_minus1
        writer.ue(HEIGHT / 16 - 1) // pic_height_in_map_units_minus1
        writer.u(1, 1) // frame_mbs_only_flag
        writer.u(1, 1) // direct_8x8_inference_flag
        writer.u(1, 0) // frame_cropping_flag
        writer.u(1, 0) // vui_parameters_present_flag
        writer.stopBit()
        return writer.toByteArray()
    }

    fun pps(): ByteArray = byteArrayOf(
        0x68, // nal_ref_idc=3, nal_unit_type=8
        0xEE.toByte(), 0x3C, 0x80.toByte(),
    )

    /** An IDR slice: `first_mb_in_slice = 0`, type 5. */
    fun idrSlice(payloadBytes: Int = 32): ByteArray = slice(0x65, payloadBytes)

    /** A non-IDR slice: `first_mb_in_slice = 0`, type 1. */
    fun pSlice(payloadBytes: Int = 24): ByteArray = slice(0x41, payloadBytes)

    private fun slice(header: Int, payloadBytes: Int): ByteArray {
        val writer = BitWriter()
        writer.u(8, header)
        writer.ue(0) // first_mb_in_slice
        writer.ue(7) // slice_type: all intra (only used as filler here)
        writer.ue(0) // pic_parameter_set_id
        writer.stopBit()
        val head = writer.toByteArray()
        return head + ByteArray(payloadBytes) { index -> (index * 7 + 1).toByte() }
    }

    /** One AVCC access unit: `[length][nal]` per NAL, as MediaMuxer writes it. */
    fun avccAccessUnit(vararg nals: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        for (nal in nals) {
            out.write((nal.size ushr 24) and 0xFF)
            out.write((nal.size ushr 16) and 0xFF)
            out.write((nal.size ushr 8) and 0xFF)
            out.write(nal.size and 0xFF)
            out.write(nal)
        }
        return out.toByteArray()
    }

    /** One Annex-B access unit, with 4-byte start codes. */
    fun annexBAccessUnit(vararg nals: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        for (nal in nals) {
            out.write(byteArrayOf(0, 0, 0, 1))
            out.write(nal)
        }
        return out.toByteArray()
    }

    /** `ftyp` + `mdat` only, which is what a crash leaves behind. */
    fun headerless(frames: Int, avcc: Boolean = true, truncateTail: Boolean = false): ByteArray {
        val payload = ByteArrayOutputStream()
        for (index in 0 until frames) {
            val unit = if (avcc) {
                if (index == 0) avccAccessUnit(sps(), pps(), idrSlice())
                else avccAccessUnit(pSlice())
            } else {
                if (index == 0) annexBAccessUnit(sps(), pps(), idrSlice())
                else annexBAccessUnit(pSlice())
            }
            payload.write(unit)
        }
        var payloadBytes = payload.toByteArray()
        if (truncateTail && payloadBytes.size > 8) {
            payloadBytes = payloadBytes.copyOf(payloadBytes.size - 12)
        }
        return box("ftyp", ftypPayload()) + box("mdat", payloadBytes)
    }

    fun box(type: String, payload: ByteArray, sizeOverride: Long? = null): ByteArray {
        val out = ByteArrayOutputStream()
        val size = sizeOverride ?: (payload.size + 8).toLong()
        writeUInt32(out, size)
        out.write(type.toByteArray(Charsets.US_ASCII))
        out.write(payload)
        return out.toByteArray()
    }

    private fun ftypPayload(): ByteArray {
        val out = ByteArrayOutputStream()
        out.write("isom".toByteArray(Charsets.US_ASCII))
        writeUInt32(out, 512)
        out.write("isom".toByteArray(Charsets.US_ASCII))
        out.write("iso2".toByteArray(Charsets.US_ASCII))
        out.write("avc1".toByteArray(Charsets.US_ASCII))
        out.write("mp41".toByteArray(Charsets.US_ASCII))
        return out.toByteArray()
    }

    private fun writeUInt32(out: ByteArrayOutputStream, value: Long) {
        out.write(((value shr 24) and 0xFF).toInt())
        out.write(((value shr 16) and 0xFF).toInt())
        out.write(((value shr 8) and 0xFF).toInt())
        out.write((value and 0xFF).toInt())
    }

    /** MSB-first bit writer used to synthesise the SPS and slice headers. */
    private class BitWriter {
        private val bytes = ByteArrayOutputStream()
        private var current = 0
        private var bits = 0

        fun u(count: Int, value: Int) {
            for (index in count - 1 downTo 0) {
                writeBit((value shr index) and 1)
            }
        }

        fun ue(value: Int) {
            val code = value + 1
            val length = 32 - Integer.numberOfLeadingZeros(code)
            repeat(length - 1) { writeBit(0) }
            u(length, code)
        }

        fun stopBit() {
            writeBit(1)
            while (bits != 0) writeBit(0)
        }

        private fun writeBit(bit: Int) {
            current = (current shl 1) or bit
            bits++
            if (bits == 8) {
                bytes.write(current)
                current = 0
                bits = 0
            }
        }

        fun toByteArray(): ByteArray = bytes.toByteArray()
    }
}
