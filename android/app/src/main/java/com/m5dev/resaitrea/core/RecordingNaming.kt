// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter

/** Naming and location rules for recordings saved to `DCIM/ReSaitrea`. */
object RecordingNaming {
    const val ALBUM = "ReSaitrea"
    const val PREFIX = "ReSaitrea"
    const val MIME_TYPE = "video/mp4"
    const val EXTENSION = "mp4"

    private val TIMESTAMP: DateTimeFormatter =
        DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss")

    fun timestamp(startedAtMillis: Long, zone: ZoneId = ZoneId.systemDefault()): String =
        TIMESTAMP.format(Instant.ofEpochMilli(startedAtMillis).atZone(zone))

    /** `ReSaitrea_20261128_120000.mp4`, the name shown in the gallery. */
    fun displayName(
        startedAtMillis: Long,
        index: Int = 0,
        prefix: String = PREFIX,
        zone: ZoneId = ZoneId.systemDefault(),
    ): String {
        val base = "${sanitizePrefix(prefix)}_${timestamp(startedAtMillis, zone)}"
        return if (index <= 0) "$base.$EXTENSION" else "$base-$index.$EXTENSION"
    }

    /**
     * Adds `-2`, `-3`, ... before the extension until the name is free.
     * `exists` is injected so the rule is testable without a filesystem.
     */
    fun uniqueName(candidate: String, exists: (String) -> Boolean): String {
        if (!exists(candidate)) return candidate
        val stem = candidate.substringBeforeLast('.', candidate)
        val extension = candidate.substringAfterLast('.', "")
        var index = 2
        while (true) {
            val next = if (extension.isEmpty()) "$stem-$index" else "$stem-$index.$extension"
            if (!exists(next)) return next
            index++
        }
    }

    /** Keeps prefixes safe for `MediaStore.DISPLAY_NAME`. */
    fun sanitizePrefix(prefix: String): String {
        val cleaned = prefix.trim().map { character ->
            when {
                character.isLetterOrDigit() -> character
                character == '-' || character == '_' -> character
                else -> '_'
            }
        }.joinToString("")
        return cleaned.ifEmpty { PREFIX }
    }

    /** Relative path of the album inside `MediaStore`'s video collection. */
    fun relativePath(): String = "DCIM/$ALBUM"
}
