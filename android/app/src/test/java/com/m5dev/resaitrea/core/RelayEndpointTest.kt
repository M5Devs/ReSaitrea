// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RelayEndpointTest {

    @Test
    fun bareHostGetsWebSocketSchemeAndDefaultPath() {
        assertEquals("ws://192.168.1.10:8080/stream", RelayEndpoint.normalize("192.168.1.10:8080"))
        assertEquals("ws://relay.lan/stream", RelayEndpoint.normalize("relay.lan"))
    }

    @Test
    fun httpSchemesMapToWebSocketSchemes() {
        assertEquals("ws://host:80/stream", RelayEndpoint.normalize("http://host:80"))
        assertEquals("wss://relay.example.com/stream", RelayEndpoint.normalize("https://relay.example.com"))
    }

    @Test
    fun explicitSchemeAndPathArePreserved() {
        assertEquals("wss://relay.example.com/live", RelayEndpoint.normalize("wss://relay.example.com/live"))
        assertEquals("ws://phone.local/stream", RelayEndpoint.normalize(" ws://phone.local/ "))
    }

    @Test
    fun trailingSlashIsRemovedButPathKept() {
        assertEquals("wss://relay.example.com/stream", RelayEndpoint.normalize("wss://relay.example.com/"))
        assertEquals("wss://relay.example.com/a/b", RelayEndpoint.normalize("wss://relay.example.com/a/b/"))
    }

    @Test
    fun invalidInputIsRejected() {
        assertNull(RelayEndpoint.normalize(""))
        assertNull(RelayEndpoint.normalize("   "))
        assertNull(RelayEndpoint.normalize("has space host"))
        assertNull(RelayEndpoint.normalize("ws://host:notaport"))
        assertNull(RelayEndpoint.normalize("ws://host:70000"))
        assertNull(RelayEndpoint.normalize("ftp://host"))
        assertNull(RelayEndpoint.normalize("ws://"))
    }

    @Test
    fun tlsDetectionFollowsTheScheme() {
        assertTrue(RelayEndpoint.needsTls("https://relay.example.com"))
        assertTrue(RelayEndpoint.needsTls("wss://relay.example.com"))
        assertEquals(false, RelayEndpoint.needsTls("192.168.0.5:9000"))
    }

    @Test
    fun tokenIsAppendedOnceAndHiddenWhenRedacted() {
        val endpoint = RelayEndpoint.parse("wss://relay.example.com", "s3cret").getOrThrow()
        assertEquals("wss://relay.example.com/stream?token=s3cret", endpoint.connectUrl)
        assertEquals("wss://relay.example.com/stream?token=***", endpoint.redacted)
        assertEquals("relay.example.com", endpoint.displayHost)
        assertTrue(endpoint.secure)
    }

    @Test
    fun tokenOnUrlWithQueryUsesAmpersand() {
        val endpoint = RelayEndpoint(
            url = "wss://relay.example.com/stream?room=42",
            token = "abc",
        )
        assertEquals("wss://relay.example.com/stream?room=42&token=abc", endpoint.connectUrl)
    }

    @Test
    fun reservedTokenCharactersAreRejected() {
        assertTrue(RelayEndpoint.parse("wss://relay.example.com", "a=b").isFailure)
        assertTrue(RelayEndpoint.parse("wss://relay.example.com", "a&b").isFailure)
        assertTrue(RelayEndpoint.parse("wss://relay.example.com", "a#b").isFailure)
        assertEquals(
            "s3cret",
            RelayEndpoint.parse("wss://relay.example.com", "  s3cret  ").getOrThrow().token,
        )
    }

    @Test
    fun parseFailsOnUnusableUrl() {
        val result = RelayEndpoint.parse("   ")
        assertTrue(result.isFailure)
        assertEquals("invalid relay URL", result.exceptionOrNull()?.message)
    }
}
