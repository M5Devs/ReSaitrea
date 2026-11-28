// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import com.m5dev.resaitrea.core.repair.AvcConfig
import com.m5dev.resaitrea.core.repair.ByteArraySource
import com.m5dev.resaitrea.core.repair.Framing
import com.m5dev.resaitrea.core.repair.MdatScanner
import com.m5dev.resaitrea.core.repair.Mp4Boxes
import com.m5dev.resaitrea.core.repair.Mp4RepairPlanner
import com.m5dev.resaitrea.core.repair.SpsParser
import com.m5dev.resaitrea.core.repair.stripEmulation
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The repair tool is the safety net for a muxer that never finished: these tests
 * feed it the files a crash really leaves (no `moov`, sometimes truncated) and
 * check that it recovers decodable samples, the codec config and plausible
 * timing.
 */
class Mp4RepairTest {

    @Test
    fun `sps parser reads the real frame size`() {
        val info = SpsParser.parse(TestMp4.sps())
        assertNotNull(info)
        assertEquals(TestMp4.WIDTH, info!!.width)
        assertEquals(TestMp4.HEIGHT, info.height)
        assertEquals(66, info.profile)
    }

    @Test
    fun `sps parser rejects a non-SPS NAL`() {
        assertNull(SpsParser.parse(TestMp4.idrSlice()))
    }

    @Test
    fun `emulation prevention bytes are removed`() {
        val withPrevention = byteArrayOf(0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x03, 0x00)
        val stripped = stripEmulation(withPrevention, 0, withPrevention.size)
        assertEquals(6, stripped.size)
        assertEquals(0x01.toByte(), stripped[2])
    }

    @Test
    fun `box walker reports top-level boxes and payload offsets`() {
        val bytes = TestMp4.headerless(frames = 2)
        val boxes = Mp4Boxes.read(ByteArraySource(bytes), 0, bytes.size.toLong())
        assertEquals(listOf("ftyp", "mdat"), boxes.map { it.type })
        assertEquals(0L, boxes[0].offset)
        assertEquals(boxes[0].end, boxes[1].offset)
        assertEquals(bytes.size.toLong(), boxes[1].end)
    }

    @Test
    fun `mdat size zero is read as until the end of file`() {
        val payload = TestMp4.avccAccessUnit(TestMp4.sps(), TestMp4.pps(), TestMp4.idrSlice())
        val bytes = TestMp4.box("mdat", payload, sizeOverride = 0L)
        val boxes = Mp4Boxes.read(ByteArraySource(bytes), 0, bytes.size.toLong())
        assertEquals(1, boxes.size)
        assertEquals("mdat", boxes[0].type)
        assertEquals(bytes.size.toLong(), boxes[0].end)
    }

    @Test
    fun `headerless recording is rebuilt into muxable samples`() {
        val bytes = TestMp4.headerless(frames = 6)
        val plan = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 30).getOrThrow()

        assertEquals(6, plan.samples.size)
        assertEquals(TestMp4.WIDTH, plan.video.width)
        assertEquals(TestMp4.HEIGHT, plan.video.height)
        assertEquals("video/avc", plan.video.mime)
        assertNotNull(plan.video.csd0)
        assertNotNull(plan.video.csd1)
        assertTrue("the first sample must be an IDR", plan.samples.first().keyframe)
        assertFalse("P frames are not keyframes", plan.samples[1].keyframe)
        assertEquals(Framing.AVCC, plan.framing)
        assertEquals(33_333L, plan.samples[1].ptsUs)
        assertTrue(plan.warnings.any { it.contains("no moov atom") })
    }

    @Test
    fun `sample byte ranges point at the AVCC payload in the source`() {
        val bytes = TestMp4.headerless(frames = 3)
        val plan = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 30).getOrThrow()
        val source = ByteArraySource(bytes)
        for (sample in plan.samples) {
            assertNull("AVCC samples are reused in place", sample.bytes)
            val slice = source.read(sample.sourceOffset, sample.size)
            assertEquals(sample.size, slice.size)
            // The range starts with a 4-byte NAL length, never with a start code.
            assertTrue(
                "sample must begin with a length prefix",
                !(slice[0].toInt() == 0 && slice[1].toInt() == 0 && slice[2].toInt() == 0 &&
                    slice[3].toInt() == 1),
            )
        }
    }

    @Test
    fun `truncated tail is reported and the complete frames are kept`() {
        val bytes = TestMp4.headerless(frames = 5, truncateTail = true)
        val plan = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 24).getOrThrow()
        assertEquals(4, plan.samples.size)
        assertTrue(plan.warnings.any { it.contains("ends mid-sample") })
        assertEquals(24, plan.assumedFps)
    }

    @Test
    fun `annex-b recording is re-framed as avcc`() {
        val bytes = TestMp4.headerless(frames = 4, avcc = false)
        val plan = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 30).getOrThrow()
        assertEquals(4, plan.samples.size)
        assertEquals(Framing.ANNEX_B, plan.framing)
        assertTrue(plan.warnings.any { it.contains("Annex-B") })
        for (sample in plan.samples) {
            val payload = sample.bytes
            assertNotNull("Annex-B samples are copied", payload)
            assertEquals(sample.size, payload!!.size)
            val firstLength = ((payload[0].toInt() and 0xFF) shl 24) or
                ((payload[1].toInt() and 0xFF) shl 16) or
                ((payload[2].toInt() and 0xFF) shl 8) or
                (payload[3].toInt() and 0xFF)
            assertTrue("re-framed sample starts with a length", firstLength in 1 until payload.size)
        }
        assertNotNull(plan.video.csd0)
        assertNotNull(plan.video.csd1)
    }

    @Test
    fun `a file without an mdat cannot be repaired`() {
        val bytes = TestMp4.box("ftyp", byteArrayOf(1, 2, 3, 4))
        val result = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 30)
        assertTrue(result.isFailure)
        assertTrue(result.exceptionOrNull()!!.message!!.contains("no mdat"))
    }

    @Test
    fun `a file without codec config is refused instead of muxed blind`() {
        val payload = TestMp4.avccAccessUnit(TestMp4.idrSlice())
        val bytes = TestMp4.box("ftyp", byteArrayOf(1, 2, 3, 4)) +
            TestMp4.box("mdat", payload)
        val result = Mp4RepairPlanner.plan(ByteArraySource(bytes), assumedFps = 30)
        assertTrue(result.isFailure)
        assertTrue(result.exceptionOrNull()!!.message!!.contains("SPS"))
    }

    @Test
    fun `avcC record supplies codec config and length size`() {
        val sps = TestMp4.sps()
        val pps = TestMp4.pps()
        val record = byteArrayOf(1, 0x42, 0x00, 0x1E, 0xFF.toByte(), 0xE1.toByte()) +
            byteArrayOf((sps.size shr 8).toByte(), (sps.size and 0xFF).toByte()) + sps +
            byteArrayOf(1, (pps.size shr 8).toByte(), (pps.size and 0xFF).toByte()) + pps
        val config = AvcConfig.parse(record)
        assertNotNull(config)
        assertEquals(4, config!!.lengthSize)
        assertTrue(sps.contentEquals(config.sps))
        assertTrue(pps.contentEquals(config.pps))
    }

    @Test
    fun `scanner groups NAL units into one sample per frame`() {
        val bytes = TestMp4.headerless(frames = 8)
        val boxes = Mp4Boxes.read(ByteArraySource(bytes), 0, bytes.size.toLong())
        val mdat = boxes.first { it.type == "mdat" }
        val scan = MdatScanner.scan(ByteArraySource(bytes), mdat)
        assertEquals(8, scan.samples.size)
        assertFalse(scan.truncated)
        assertNotNull(scan.sps)
        assertNotNull(scan.pps)
    }
}
