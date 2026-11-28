// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PairingTest {

    @Test
    fun deepLinkIsParsedWithPercentEncoding() {
        val payload = Pairing.parse(
            "resaitrea://pair?url=wss%3A%2F%2Frelay.example.com%2Fstream&token=s3cret&name=Desk",
        ).getOrThrow()
        assertEquals("wss://relay.example.com/stream", payload.endpoint.url)
        assertEquals("s3cret", payload.endpoint.token)
        assertEquals("Desk", payload.label)
    }

    @Test
    fun deepLinkWithoutPathGetsTheDefaultStreamPath() {
        val payload = Pairing.parse(
            "resaitrea://pair?url=192.168.1.20%3A9000&token=abc",
        ).getOrThrow()
        assertEquals("ws://192.168.1.20:9000/stream", payload.endpoint.url)
        assertEquals("abc", payload.endpoint.token)
        assertNull(payload.label)
    }

    @Test
    fun jsonPairingBlobIsParsed() {
        val payload = Pairing.parse(
            """{"url":"wss://relay.example.com/stream","token":"tok","name":"Desk"}""",
        ).getOrThrow()
        assertEquals("wss://relay.example.com/stream", payload.endpoint.url)
        assertEquals("tok", payload.endpoint.token)
        assertEquals("Desk", payload.label)
    }

    @Test
    fun jsonWithoutTokenIsAccepted() {
        val payload = Pairing.parse("""{"url":"ws://10.0.0.5:8080"}""").getOrThrow()
        assertEquals("ws://10.0.0.5:8080/stream", payload.endpoint.url)
        assertEquals("", payload.endpoint.token)
    }

    @Test
    fun plainUrlKeepsItsTokenSeparately() {
        val payload = Pairing.parse("wss://relay.example.com/stream?token=abc123").getOrThrow()
        assertEquals("wss://relay.example.com/stream", payload.endpoint.url)
        assertEquals("abc123", payload.endpoint.token)
        assertEquals("wss://relay.example.com/stream?token=abc123", payload.endpoint.connectUrl)
    }

    @Test
    fun plainUrlWithoutTokenStillWorks() {
        val payload = Pairing.parse("relay.lan:9000").getOrThrow()
        assertEquals("ws://relay.lan:9000/stream", payload.endpoint.url)
        assertEquals("", payload.endpoint.token)
    }

    @Test
    fun otherQueryParametersSurviveTokenRemoval() {
        val payload = Pairing.parse("wss://relay.example.com/stream?room=7&token=t1").getOrThrow()
        assertEquals("wss://relay.example.com/stream?room=7", payload.endpoint.url)
        assertEquals("t1", payload.endpoint.token)
    }

    @Test
    fun brokenCodesAreRejected() {
        assertTrue(Pairing.parse("").isFailure)
        assertTrue(Pairing.parse("   ").isFailure)
        assertTrue(Pairing.parse("resaitrea://pair?token=abc").isFailure)
        assertTrue(Pairing.parse("""{"token":"abc"}""").isFailure)
        assertTrue(Pairing.parse("ftp://relay.example.com").isFailure)
        assertEquals(
            "empty pairing code",
            Pairing.parse("").exceptionOrNull()?.message,
        )
    }

    @Test
    fun absurdLabelsAreDropped() {
        val payload = Pairing.parse(
            "resaitrea://pair?url=wss%3A%2F%2Fhost.example.com&name=${"x".repeat(80)}",
        ).getOrThrow()
        assertNull(payload.label)
    }
}
