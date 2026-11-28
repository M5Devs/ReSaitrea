// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import com.m5dev.resaitrea.core.recovery.JournalEntry
import com.m5dev.resaitrea.core.recovery.RecordingJournal
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The journal is the only record of a recording that died with the process, so
 * its parser has to survive names with tabs, newlines and backslashes - and has
 * to refuse lines it cannot trust.
 */
class RecordingJournalTest {

    @Test
    fun `a pending row entry survives a round trip`() {
        val entry = JournalEntry(
            id = "rec-1",
            displayName = "ReSaitrea_20261128_120000.mp4",
            startedAtMs = 1_800_000_000_000,
            pendingUri = "content://media/external/video/media/42",
        )
        val decoded = RecordingJournal.decode(RecordingJournal.encode(entry))
        assertEquals(entry, decoded)
    }

    @Test
    fun `separators in a display name are escaped, not split`() {
        val entry = JournalEntry(
            id = "rec\t2",
            displayName = "take\twith\ttabs\nand\\slashes",
            startedAtMs = 10,
            workingFile = "/data/user/0/app/files/recordings/inprogress-10.mp4",
        )
        val decoded = RecordingJournal.decode(RecordingJournal.encode(entry))
        assertEquals(entry, decoded)
        assertTrue(RecordingJournal.encode(entry).lines().size == 1)
    }

    @Test
    fun `empty targets collapse to null`() {
        val decoded = RecordingJournal.decode(RecordingJournal.encode(
            JournalEntry(id = "rec-3", displayName = "x", startedAtMs = 5),
        ))
        assertNull(decoded!!.pendingUri)
        assertNull(decoded.workingFile)
        assertFalse(decoded.hasTarget)
    }

    @Test
    fun `malformed lines are rejected`() {
        assertNull(RecordingJournal.decode(""))
        assertNull(RecordingJournal.decode("only-one-field"))
        assertNull(RecordingJournal.decode("id\tname\tnot-a-number\turi\tfile"))
        assertNull(RecordingJournal.decode("\tname\t1\t\t"))
    }

    @Test
    fun `entries older than the session window are stale`() {
        val entry = JournalEntry(id = "rec-4", displayName = "x", startedAtMs = 1_000)
        assertFalse(entry.isStale(nowMs = 2_000))
        assertTrue(entry.isStale(nowMs = 1_000 + JournalEntry.DEFAULT_MAX_AGE_MS + 1))
    }
}
