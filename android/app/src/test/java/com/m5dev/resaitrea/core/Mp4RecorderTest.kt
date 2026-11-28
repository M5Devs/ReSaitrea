// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import com.m5dev.resaitrea.core.muxer.Mp4Recorder
import com.m5dev.resaitrea.core.muxer.MuxerBackend
import com.m5dev.resaitrea.core.muxer.SampleFlags
import com.m5dev.resaitrea.core.muxer.TrackFormat
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer

/**
 * Pins the rules that decide whether the MP4 opens.
 *
 * `MediaMuxer` is not available on the JVM, so the recorder talks to a backend;
 * the fake below records the exact call order, which is what these assertions
 * check - plus the timestamp clamping that keeps `writeSampleData` from throwing
 * and leaving the file without a `moov`.
 */
class Mp4RecorderTest {

    private val videoFormat = TrackFormat(
        mime = "video/avc",
        width = 1280,
        height = 720,
        csd0 = byteArrayOf(1, 2, 3),
        csd1 = byteArrayOf(4, 5),
        frameRate = 30,
    )

    private val audioFormat = TrackFormat(
        mime = "audio/mp4a-latm",
        sampleRate = 48_000,
        channelCount = 2,
        csd0 = byteArrayOf(0x12, 0x10),
    )

    @Test
    fun `video alone starts the muxer once its format arrives`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)

        assertEquals(0, recorder.addVideoTrack(videoFormat))
        assertTrue(recorder.isStarted)
        assertEquals(listOf("add:video/avc", "start"), backend.calls)
    }

    @Test
    fun `muxer does not start before the audio track when audio is expected`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)

        recorder.addVideoTrack(videoFormat)
        assertFalse("start must wait for the audio track", recorder.isStarted)
        assertEquals(listOf("add:video/avc"), backend.calls)

        recorder.addAudioTrack(audioFormat)
        assertTrue(recorder.isStarted)
        assertEquals(listOf("add:video/avc", "add:audio/mp4a-latm", "start"), backend.calls)
    }

    @Test
    fun `audio format arriving first does not throw the video track away`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)

        recorder.addAudioTrack(audioFormat)
        recorder.addVideoTrack(videoFormat)

        assertEquals(listOf("add:audio/mp4a-latm", "add:video/avc", "start"), backend.calls)
        assertEquals(2, recorder.trackCount)
        assertNull(recorder.lastError)
    }

    @Test
    fun `skipping audio lets the muxer start without an audio track`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)

        recorder.addVideoTrack(videoFormat)
        recorder.skipAudio()

        assertTrue(recorder.isStarted)
        assertEquals(1, recorder.trackCount)
    }

    @Test
    fun `a track added after start is rejected instead of silently dropped`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)

        val result = recorder.addAudioTrack(audioFormat)

        assertEquals(-1, result)
        assertNotNull(recorder.lastError)
        assertEquals(1, recorder.trackCount)
        assertFalse("no addTrack call may follow start", backend.calls.contains("add:audio/mp4a-latm"))
    }

    @Test
    fun `video format without SPS or PPS is refused`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)

        val result = recorder.addVideoTrack(videoFormat.copy(csd1 = null))

        assertEquals(-1, result)
        assertFalse(recorder.isStarted)
        assertTrue(recorder.lastError!!.contains("SPS"))
        assertTrue(backend.calls.isEmpty())
    }

    @Test
    fun `audio format without codec config is refused`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)

        assertEquals(-1, recorder.addAudioTrack(audioFormat.copy(csd0 = null)))
    }

    @Test
    fun `timestamps that go backwards are clamped to stay increasing`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)

        recorder.write(buffer(10), 0, 10, 1_000_000, 0, isVideo = true)
        recorder.write(buffer(10), 0, 10, 900_000, 0, isVideo = true)
        recorder.write(buffer(10), 0, 10, 900_000, 0, isVideo = true)
        recorder.write(buffer(10), 0, 10, 950_000, 0, isVideo = true)

        val stamps = backend.writes.map { it.ptsUs }
        assertEquals(listOf(1_000_000L, 1_000_001L, 1_000_002L, 1_000_003L), stamps)
        assertEquals(3, recorder.finish().clampedTimestamps)
    }

    @Test
    fun `audio and video timestamps are clamped per track`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)
        recorder.addVideoTrack(videoFormat)
        recorder.addAudioTrack(audioFormat)

        recorder.write(buffer(4), 0, 4, 500_000, 0, isVideo = true)
        recorder.write(buffer(4), 0, 4, 100_000, 0, isVideo = false)
        recorder.write(buffer(4), 0, 4, 200_000, 0, isVideo = false)

        assertEquals(listOf(500_000L, 100_000L, 200_000L), backend.writes.map { it.ptsUs })
    }

    @Test
    fun `codec config buffers are not written as samples`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)

        val accepted = recorder.write(
            buffer(8),
            0,
            8,
            0,
            SampleFlags.CODE_CONFIG,
            isVideo = true,
        )

        assertFalse(accepted)
        assertTrue(backend.writes.isEmpty())
    }

    @Test
    fun `samples written before start are dropped and counted`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = true)
        recorder.addVideoTrack(videoFormat)

        assertFalse(recorder.write(buffer(4), 0, 4, 0, 0, isVideo = true))
        val result = recorder.finish()

        assertEquals(0L, result.samples)
        assertEquals(1L, result.droppedSamples)
        assertFalse(result.ok)
    }

    @Test
    fun `stop runs before release and the muxer is released exactly once`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)
        recorder.write(buffer(16), 0, 16, 0, SampleFlags.KEY_FRAME, isVideo = true)

        val result = recorder.finish()
        recorder.finish()

        assertEquals(listOf("add:video/avc", "start", "write", "stop", "release"), backend.calls)
        assertTrue(result.ok)
        assertEquals(16L, result.bytes)
        assertEquals(1L, result.samples)
    }

    @Test
    fun `stop is attempted even when a write failed`() {
        val backend = FakeMuxer().apply { failNextWrite = true }
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)

        recorder.write(buffer(16), 0, 16, 0, 0, isVideo = true)
        val result = recorder.finish()

        assertTrue("a failed write must not skip stop()", backend.calls.contains("stop"))
        assertTrue(backend.calls.indexOf("stop") < backend.calls.indexOf("release"))
        assertFalse(result.ok)
        assertNotNull(result.error)
    }

    @Test
    fun `nothing is written after finish`() {
        val backend = FakeMuxer()
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)
        recorder.finish()

        assertFalse(recorder.write(buffer(4), 0, 4, 0, 0, isVideo = true))
        assertEquals(0, backend.writes.size)
    }

    @Test
    fun `stop failure is reported and release still happens`() {
        val backend = FakeMuxer().apply { failStop = true }
        val recorder = Mp4Recorder(backend, expectAudio = false)
        recorder.addVideoTrack(videoFormat)
        recorder.write(buffer(4), 0, 4, 0, 0, isVideo = true)

        val result = recorder.finish()

        assertFalse(result.stopped)
        assertTrue(backend.calls.contains("release"))
        assertTrue(result.error!!.contains("stop"))
    }

    private fun buffer(size: Int): ByteBuffer = ByteBuffer.allocate(size)

    /** Records the call order and can fail on demand. */
    private class FakeMuxer : MuxerBackend {
        val calls = ArrayList<String>()
        val writes = ArrayList<Write>()
        var failNextWrite = false
        var failStop = false
        private var tracks = 0
        private var started = false

        data class Write(val track: Int, val ptsUs: Long, val flags: Int)

        override fun addTrack(format: TrackFormat): Int {
            check(!started) { "addTrack after start" }
            calls.add("add:${format.mime}")
            return tracks++
        }

        override fun start() {
            calls.add("start")
            started = true
        }

        override fun writeSampleData(
            track: Int,
            buffer: ByteBuffer,
            offset: Int,
            size: Int,
            presentationTimeUs: Long,
            flags: Int,
        ) {
            check(started) { "write before start" }
            if (calls.lastOrNull() != "write") calls.add("write")
            if (failNextWrite) {
                failNextWrite = false
                throw IllegalStateException("timestampUs $presentationTimeUs < lastTimestampUs")
            }
            writes.add(Write(track, presentationTimeUs, flags))
        }

        override fun stop() {
            calls.add("stop")
            started = false
            if (failStop) throw IllegalStateException("muxer stopped twice")
        }

        override fun release() {
            calls.add("release")
        }
    }
}
