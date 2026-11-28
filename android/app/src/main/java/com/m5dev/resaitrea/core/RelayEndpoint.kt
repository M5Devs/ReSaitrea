// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/**
 * Where the tunnel should go.
 *
 * The relay speaks RSWire over the same WebSocket endpoint the OBS plugin and
 * the desktop app use, so a user pasting `relay.example.com` must end up with
 * the same URL the desktop builds.
 */
data class RelayEndpoint(
    val url: String,
    val token: String = "",
    val secure: Boolean = url.startsWith("wss://", ignoreCase = true),
) {
    /** URL handed to the transport, token appended the way libresaitrea expects. */
    val connectUrl: String
        get() {
            if (token.isEmpty()) return url
            val separator = if (url.contains('?')) '&' else '?'
            return "$url${separator}token=$token"
        }

    /** Safe to log or paste into a crash report. */
    val redacted: String
        get() = if (token.isEmpty()) url else "$url?token=***"

    val displayHost: String
        get() = url.substringAfter("://", url).substringBefore('/').substringBefore('?')

    companion object {
        const val DEFAULT_PATH = "/stream"

        /**
         * Normalises whatever the user typed into a WebSocket URL.
         *
         * Accepts `ws://`, `wss://`, `http://`, `https://` or a bare
         * `host[:port][/path]`. A bare host is assumed to be `ws://`, because a
         * phone on the same network usually talks to a local relay first.
         */
        fun normalize(input: String): String? {
            val trimmed = input.trim().trimEnd('/')
            if (trimmed.isEmpty() || trimmed.contains(' ')) return null

            val lower = trimmed.lowercase()
            val withScheme = when {
                lower.startsWith("ws://") || lower.startsWith("wss://") -> trimmed
                lower.startsWith("https://") -> "wss://" + trimmed.substring(8)
                lower.startsWith("http://") -> "ws://" + trimmed.substring(7)
                else -> "ws://$trimmed"
            }

            val scheme = withScheme.substringBefore("://").lowercase()
            if (scheme != "ws" && scheme != "wss") return null

            val rest = withScheme.substringAfter("://")
            val authority = rest.substringBefore('/')
            if (authority.isEmpty()) return null
            val host = authority.substringBefore(':')
            if (host.isEmpty() || host.startsWith(':')) return null
            if (authority.contains(':')) {
                val port = authority.substringAfter(':').toIntOrNull() ?: return null
                if (port !in 1..65535) return null
            }

            val path = rest.substringAfter('/', "")
            val normalizedPath = if (path.isEmpty()) DEFAULT_PATH else "/$path"
            return "$scheme://$authority$normalizedPath"
        }

        fun parse(input: String, token: String = ""): Result<RelayEndpoint> {
            val normalized = normalize(input)
                ?: return Result.failure(IllegalArgumentException("invalid relay URL"))
            val cleanToken = token.trim()
            if (cleanToken.any { it == '&' || it == '=' || it == '#' || it == '?' }) {
                return Result.failure(
                    IllegalArgumentException("token must not contain & = # or ?"),
                )
            }
            return Result.success(
                RelayEndpoint(
                    url = normalized,
                    token = cleanToken,
                    secure = normalized.startsWith("wss://", ignoreCase = true),
                ),
            )
        }

        /**
         * True when the URL needs TLS. Every shipped build has it (the Android
         * CMake build fails without a TLS backend), so this is only useful for
         * explaining an older or custom library.
         */
        fun needsTls(input: String): Boolean {
            val normalized = normalize(input) ?: return false
            return normalized.startsWith("wss://", ignoreCase = true)
        }
    }
}

/** Row formatting for the live-throughput counters. */
object StatsFormat {
    fun dropRatePercent(dropped: Long, sent: Long): Double {
        val total = dropped + sent
        if (total <= 0L) return 0.0
        return dropped.toDouble() * 100.0 / total.toDouble()
    }

    fun humanCount(value: Long): String = when {
        value < 1_000L -> value.toString()
        value < 1_000_000L -> formatOneDecimal(value / 1_000.0) + "k"
        else -> formatOneDecimal(value / 1_000_000.0) + "M"
    }

    fun humanBytes(bytes: Long): String {
        if (bytes < 1024L) return "$bytes B"
        val units = listOf("KB", "MB", "GB", "TB")
        var value = bytes.toDouble()
        var unit = -1
        while (value >= 1024.0 && unit < units.lastIndex) {
            value /= 1024.0
            unit++
        }
        return formatOneDecimal(value) + " " + units[unit]
    }

    fun mmss(totalMillis: Long): String {
        val totalSeconds = totalMillis.coerceAtLeast(0L) / 1000
        val seconds = totalSeconds % 60
        val minutes = totalSeconds / 60
        val hours = minutes / 60
        return if (hours > 0) {
            String.format(java.util.Locale.US, "%d:%02d:%02d", hours, minutes % 60, seconds)
        } else {
            String.format(java.util.Locale.US, "%02d:%02d", minutes, seconds)
        }
    }

    fun liveSummary(sent: Long, dropped: Long, queueDepth: Long): String {
        val rate = dropRatePercent(dropped, sent)
        return "sent ${humanCount(sent)} · dropped ${humanCount(dropped)} " +
            "(${formatOneDecimal(rate)}%) · queue $queueDepth"
    }

    private fun formatOneDecimal(value: Double): String =
        String.format(java.util.Locale.US, "%.1f", value)
}
