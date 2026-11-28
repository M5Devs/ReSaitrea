// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import java.io.File
import java.nio.file.Files
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class CrashReportStoreTest {

    private lateinit var directory: File

    @Before
    fun setUp() {
        directory = Files.createTempDirectory("resaitrea-crash").toFile()
    }

    @After
    fun tearDown() {
        directory.deleteRecursively()
    }

    @Test
    fun reportCarriesTheFactsAMaintainerNeeds() {
        val failure = IllegalStateException("tunnel closed by peer")
        val report = CrashReportStore.build(
            throwable = failure,
            capturedAt = 1_700_000_000_000L,
            appVersion = "0.1.0 (1)",
            deviceSummary = "android=15 (sdk 35), model=Google Pixel 8",
            extraContext = mapOf("thread" to "main"),
        )
        assertTrue(report.text.contains("exception: java.lang.IllegalStateException"))
        assertTrue(report.text.contains("message: tunnel closed by peer"))
        assertTrue(report.text.contains("app: 0.1.0 (1)"))
        assertTrue(report.text.contains("device: android=15"))
        assertTrue(report.text.contains("thread: main"))
        assertTrue(report.text.contains("stack:"))
        assertTrue(report.text.contains("IllegalStateException"))
    }

    @Test
    fun secretsNeverReachTheReport() {
        val report = CrashReportStore.build(
            throwable = IllegalStateException(
                "connect wss://relay.example.com/stream?token=supersecret failed",
            ),
            capturedAt = 1_700_000_000_000L,
            appVersion = "0.1.0 (1)",
            deviceSummary = "android=15",
            nativeLastError = "rtmp://user:pw@ingest.example.com/live/key1234",
            extraContext = mapOf("relay" to "url=srt://u:p@relay:9000"),
        )
        for (secret in listOf("supersecret", "key1234", "u:p@relay")) {
            assertFalse("report leaked $secret", report.text.contains(secret))
        }
        assertTrue(report.text.contains("relay.example.com"))
    }

    @Test
    fun savePrunesOldReportsAndLatestReadsTheNewest() {
        repeat(CrashReportStore.MAX_REPORTS + 2) { index ->
            val report = CrashReportStore.build(
                throwable = RuntimeException("failure $index"),
                capturedAt = 1_700_000_000_000L + index * 1_000L,
                appVersion = "0.1.0 (1)",
                deviceSummary = "android=15",
            )
            CrashReportStore.save(directory, report)
        }
        val files = directory.listFiles { file ->
            file.name.startsWith(CrashReportStore.PREFIX)
        }!!.toList()
        assertEquals(CrashReportStore.MAX_REPORTS, files.size)

        val latest = CrashReportStore.latest(directory)
        assertTrue(latest != null)
        assertTrue(latest!!.text.contains("failure 4"))
        assertEquals("0.1.0 (1)", latest.appVersion)
    }

    @Test
    fun dismissingRemovesOnlyThatReport() {
        val first = CrashReportStore.build(
            throwable = RuntimeException("one"),
            capturedAt = 1_700_000_000_000L,
            appVersion = "0.1.0 (1)",
            deviceSummary = "android=15",
        )
        val second = CrashReportStore.build(
            throwable = RuntimeException("two"),
            capturedAt = 1_700_000_001_000L,
            appVersion = "0.1.0 (1)",
            deviceSummary = "android=15",
        )
        CrashReportStore.save(directory, first)
        CrashReportStore.save(directory, second)

        CrashReportStore.delete(directory, first.id)
        val remaining = CrashReportStore.list(directory)
        assertEquals(1, remaining.size)
        assertEquals(second.id, remaining.first().id)

        CrashReportStore.clear(directory)
        assertNull(CrashReportStore.latest(directory))
    }

    @Test
    fun deepStacksKeepBothEnds() {
        var error: Throwable = RuntimeException("root")
        repeat(30) { level ->
            error = RuntimeException("layer $level", error)
        }
        val report = CrashReportStore.build(
            throwable = error,
            capturedAt = 1_700_000_000_000L,
            appVersion = "0.1.0 (1)",
            deviceSummary = "android=15",
        )
        assertTrue(report.text.contains("layer 0"))
        assertTrue(report.text.contains("layer 29"))
        assertTrue(report.text.length > 1_000)
    }
}
