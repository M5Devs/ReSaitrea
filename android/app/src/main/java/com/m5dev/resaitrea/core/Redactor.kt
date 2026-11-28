// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

/**
 * Strips secrets from anything that ends up in a crash report.
 *
 * Mirrors the C++ helper in `core/src/redact.cpp` so a report looks the same
 * whichever side produced it: scheme, host and app name survive (they are what
 * makes a report diagnosable), credentials, stream keys, tokens and PEM key
 * bodies do not.
 */
object Redactor {
    const val MARKER = "[redacted]"

    private val userInfo = Regex("""([a-zA-Z][a-zA-Z0-9+.-]*://)([^\s/@]+)(@)""")

    private val streamKey = Regex(
        """((?:rtmp|rtmps|rtsp|srt|udp|tcp)://[^\s/]+/[^\s?#]*/)([^\s?#/]{4,})""",
        RegexOption.IGNORE_CASE,
    )

    private val querySecret = Regex(
        """((?:^|[\s?&#])[^\s=&#]*(?:token|access_token|api_key|apikey|auth|key|sig|""" +
            """signature|x-amz-signature|credential|password|pass|secret|session|jwt)""" +
            """[^\s=&#]*=)([^&\s"'#]+)""",
        RegexOption.IGNORE_CASE,
    )

    private val authorization = Regex(
        """(Authorization\s*:\s*[A-Za-z][A-Za-z0-9+.-]*\s+)([^\r\n]+)""",
        RegexOption.IGNORE_CASE,
    )

    private val bearer = Regex("""(Bearer\s+)([A-Za-z0-9._~+/=-]{8,})""")

    private val privateKey = Regex(
        """(-----BEGIN [A-Z ]*PRIVATE KEY-----)([\s\S]*?-----END [A-Z ]*PRIVATE KEY-----)""",
        RegexOption.IGNORE_CASE,
    )

    /** Replaces the second capture group of every match and keeps the rest. */
    private fun replaceSecret(pattern: Regex, input: String): String =
        pattern.replace(input) { match ->
            val groups = match.groupValues
            buildString {
                for (index in 1 until groups.size) {
                    append(if (index == 2) MARKER else groups[index])
                }
            }
        }

    fun redact(text: String?): String {
        if (text.isNullOrEmpty()) return ""
        var out = userInfo.let { replaceSecret(it, text) }
        out = replaceSecret(streamKey, out)
        out = replaceSecret(querySecret, out)
        out = replaceSecret(authorization, out)
        out = replaceSecret(bearer, out)
        out = replaceSecret(privateKey, out)
        return out
    }

    /** Convenience for URLs: the same rules, named for what callers do. */
    fun redactUrl(url: String?): String = redact(url)

    /**
     * Redacts a `key=value` line wholesale when the key looks sensitive; used
     * for environment dumps and native error snapshots that are not URLs.
     */
    fun redactLine(line: String): String {
        val equals = line.indexOf('=')
        if (equals <= 0) return redact(line)
        val key = line.substring(0, equals).lowercase()
        val sensitive = listOf(
            "token", "secret", "password", "passwd", "apikey", "api_key", "auth",
            "credential", "jwt", "session", "sig", "key",
        ).any { key.contains(it) }
        return if (sensitive) line.substring(0, equals) + "=" + MARKER else redact(line)
    }
}
