// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class RedactorTest {

    @Test
    fun hidesUrlUserInfoButKeepsTheHost() {
        assertEquals(
            "rtmp://[redacted]@ingest.example.com/live/[redacted]",
            Redactor.redactUrl("rtmp://user:pa55@ingest.example.com/live/streamkey"),
        )
    }

    @Test
    fun hidesRelayTokensInQueryStrings() {
        val redacted = Redactor.redact("wss://relay.example.com/stream?token=abc123&quality=hd")
        assertFalse(redacted.contains("abc123"))
        assertTrue(redacted.contains("token=[redacted]"))
        assertTrue(redacted.contains("quality=hd"))
    }

    @Test
    fun hidesBareKeyValueSecrets() {
        assertEquals("token=[redacted]", Redactor.redact("token=abc"))
        assertEquals("rtsp_secret=[redacted]", Redactor.redact("rtsp_secret=deadbeef"))
    }

    @Test
    fun hidesAuthorizationHeaders() {
        assertEquals(
            "Authorization: Bearer [redacted]",
            Redactor.redact("Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.payload.sig"),
        )
        assertEquals("Bearer [redacted]", Redactor.redact("Bearer abcdefghijklmnop"))
    }

    @Test
    fun hidesPrivateKeyBodies() {
        val key = """
            -----BEGIN PRIVATE KEY-----
            MIIEvQIBADANBgkqhkiG9w0BAQEFAASC
            -----END PRIVATE KEY-----
        """.trimIndent()
        val redacted = Redactor.redact(key)
        assertFalse(redacted.contains("MIIEvQIBADANBgkqhkiG9w0BAQEFAASC"))
        assertTrue(redacted.startsWith("-----BEGIN PRIVATE KEY-----"))
    }

    @Test
    fun leavesOrdinaryTextAlone() {
        val text = "relay started on 127.0.0.1:8080, 40 packets forwarded"
        assertEquals(text, Redactor.redact(text))
    }

    @Test
    fun redactLineHidesSensitiveAssignments() {
        assertEquals("relay_token=[redacted]", Redactor.redactLine("relay_token=s3cr3t"))
        assertEquals("width=1080", Redactor.redactLine("width=1080"))
    }

    @Test
    fun nullAndEmptyAreSafe() {
        assertEquals("", Redactor.redact(null))
        assertEquals("", Redactor.redact(""))
    }
}
