// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core.recovery

/**
 * One in-progress recording, written before the muxer opens.
 *
 * If the process dies mid-take, nothing calls `muxer.stop()`, so the MP4 has no
 * `moov` atom and is unplayable. The entry is what lets the next launch find
 * that file (or the pending `MediaStore` row it was being written into) and
 * hand it to the repair tool.
 *
 * The on-disk form is one tab-separated line per recording with `\`, tab and
 * newline escaped, so a display name with punctuation cannot break the parser.
 */
data class JournalEntry(
    val id: String,
    val displayName: String,
    val startedAtMs: Long,
    /** `content://` URI of a pending MediaStore row, when recording straight into it. */
    val pendingUri: String? = null,
    /** Absolute path of a working file, when recording into app storage. */
    val workingFile: String? = null,
) {
    val hasTarget: Boolean get() = pendingUri != null || workingFile != null

    fun isStale(nowMs: Long, maxAgeMs: Long = DEFAULT_MAX_AGE_MS): Boolean =
        nowMs - startedAtMs > maxAgeMs

    companion object {
        /** Anything older than this belongs to a session that will never finish. */
        const val DEFAULT_MAX_AGE_MS = 12L * 60L * 60L * 1000L
    }
}

object RecordingJournal {
    private const val FIELD_COUNT = 5
    private const val SEPARATOR = '\t'

    fun encode(entry: JournalEntry): String = listOf(
        escape(entry.id),
        escape(entry.displayName),
        entry.startedAtMs.toString(),
        escape(entry.pendingUri ?: ""),
        escape(entry.workingFile ?: ""),
    ).joinToString(SEPARATOR.toString())

    fun decode(line: String): JournalEntry? {
        val parts = splitFields(line)
        if (parts.size != FIELD_COUNT) return null
        val startedAt = parts[2].toLongOrNull() ?: return null
        val id = unescape(parts[0])
        if (id.isEmpty()) return null
        return JournalEntry(
            id = id,
            displayName = unescape(parts[1]).ifEmpty { "recording" },
            startedAtMs = startedAt,
            pendingUri = unescape(parts[3]).ifEmpty { null },
            workingFile = unescape(parts[4]).ifEmpty { null },
        )
    }

    /** Splits on separators that are not backslash-escaped. */
    private fun splitFields(line: String): List<String> {
        val fields = ArrayList<String>(FIELD_COUNT)
        val current = StringBuilder()
        var escaped = false
        for (char in line) {
            when {
                escaped -> {
                    current.append('\\').append(char)
                    escaped = false
                }
                char == '\\' -> escaped = true
                char == SEPARATOR -> {
                    fields.add(current.toString())
                    current.setLength(0)
                }
                else -> current.append(char)
            }
        }
        fields.add(current.toString())
        return fields
    }

    private fun escape(value: String): String {
        val out = StringBuilder(value.length)
        for (char in value) {
            when (char) {
                '\\' -> out.append("\\\\")
                '\t' -> out.append("\\t")
                '\n' -> out.append("\\n")
                '\r' -> out.append("\\r")
                else -> out.append(char)
            }
        }
        return out.toString()
    }

    private fun unescape(value: String): String {
        val out = StringBuilder(value.length)
        var index = 0
        while (index < value.length) {
            val char = value[index]
            if (char == '\\' && index + 1 < value.length) {
                when (value[index + 1]) {
                    '\\' -> out.append('\\')
                    't' -> out.append('\t')
                    'n' -> out.append('\n')
                    'r' -> out.append('\r')
                    else -> out.append(value[index + 1])
                }
                index += 2
            } else {
                out.append(char)
                index++
            }
        }
        return out.toString()
    }
}
