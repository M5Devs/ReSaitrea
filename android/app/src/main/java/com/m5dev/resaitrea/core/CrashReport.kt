// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.core

import java.io.File
import java.io.StringWriter
import java.io.PrintWriter
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * One crash, already redacted and formatted for a human.
 *
 * [text] is what the sheet shows and what "Copy" puts on the clipboard: the
 * full report, never the raw throwable, so nothing unredacted can be shared by
 * accident.
 */
data class CrashReport(
    val id: String,
    val capturedAt: Long,
    val text: String,
    val appVersion: String,
    val deviceSummary: String,
)

/**
 * Builds and stores crash reports in internal storage.
 *
 * Pure JVM logic on purpose (no Android calls): the redaction and formatting
 * rules are unit tested without a device, and [CrashHandler] only feeds it.
 */
object CrashReportStore {
    const val MAX_REPORTS = 3
    const val MAX_STACK_CHARS = 24_000

    /** File name pattern; the id is the prefix so a report can be re-read. */
    const val PREFIX = "crash-"
    const val SUFFIX = ".txt"

    fun build(
        throwable: Throwable,
        capturedAt: Long,
        appVersion: String,
        deviceSummary: String,
        nativeLastError: String? = null,
        extraContext: Map<String, String> = emptyMap(),
    ): CrashReport {
        val stack = StringWriter().also { writer ->
            PrintWriter(writer).use { throwable.printStackTrace(it) }
        }.toString().take(MAX_STACK_CHARS)

        val builder = StringBuilder()
        builder.append("ReSaitrea crash report\n")
        builder.append("when: ").append(formatTime(capturedAt)).append('\n')
        builder.append("app: ").append(Redactor.redact(appVersion)).append('\n')
        builder.append("device: ").append(Redactor.redact(deviceSummary)).append('\n')
        builder.append("exception: ").append(throwable::class.java.name).append('\n')
        builder.append("message: ").append(Redactor.redact(throwable.message)).append('\n')
        if (extraContext.isNotEmpty()) {
            builder.append("\ncontext:\n")
            extraContext.toSortedMap().forEach { (key, value) ->
                builder.append("  ").append(key).append(": ")
                    .append(Redactor.redact(value)).append('\n')
            }
        }
        if (!nativeLastError.isNullOrBlank()) {
            builder.append("\nnative:\n")
            nativeLastError.lineSequence()
                .take(20)
                .forEach { builder.append("  ").append(Redactor.redact(it)).append('\n') }
        }
        builder.append("\nstack:\n").append(Redactor.redact(stack))
        if (stack.length >= MAX_STACK_CHARS) {
            builder.append("\n(stack truncated at ").append(MAX_STACK_CHARS).append(" characters)")
        }

        return CrashReport(
            id = formatId(capturedAt),
            capturedAt = capturedAt,
            text = builder.toString(),
            appVersion = appVersion,
            deviceSummary = Redactor.redact(deviceSummary),
        )
    }

    private fun prune(directory: File, keep: Int) {
        val files = directory.listFiles { candidate ->
            candidate.isFile && candidate.name.startsWith(PREFIX) && candidate.name.endsWith(SUFFIX)
        } ?: return
        files.sortedByDescending { it.name }.drop(keep).forEach { it.delete() }
    }

    /** Writes [report] and prunes older ones. Returns the file written. */
    fun save(directory: File, report: CrashReport): File {
        directory.mkdirs()
        val file = File(directory, PREFIX + report.id + SUFFIX)
        file.writeText(report.text)
        prune(directory, keep = MAX_REPORTS)
        return file
    }

    /** Newest first; unreadable files are skipped rather than thrown over. */
    fun list(directory: File): List<CrashReport> {
        val files = directory.listFiles { candidate ->
            candidate.isFile && candidate.name.startsWith(PREFIX) && candidate.name.endsWith(SUFFIX)
        } ?: return emptyList()
        return files.sortedByDescending { it.name }
            .mapNotNull { file -> read(file) }
    }

    fun latest(directory: File): CrashReport? = list(directory).firstOrNull()

    fun delete(directory: File, id: String) {
        File(directory, PREFIX + id + SUFFIX).delete()
    }

    fun clear(directory: File) {
        list(directory).forEach { delete(directory, it.id) }
    }

    private fun read(file: File): CrashReport? = runCatching {
        val text = file.readText()
        val stamp = file.name.removePrefix(PREFIX).removeSuffix(SUFFIX)
        CrashReport(
            id = stamp,
            capturedAt = parseId(stamp),
            text = text,
            appVersion = field(text, "app: ") ?: "unknown",
            deviceSummary = field(text, "device: ") ?: "unknown",
        )
    }.getOrNull()

    private fun field(text: String, prefix: String): String? =
        text.lineSequence().firstOrNull { it.startsWith(prefix) }?.removePrefix(prefix)

    private fun formatTime(millis: Long): String =
        SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss.SSSZ", Locale.US).format(Date(millis))

    private fun formatId(millis: Long): String =
        SimpleDateFormat("yyyyMMdd-HHmmss-SSS", Locale.US).format(Date(millis))

    private fun parseId(id: String): Long = runCatching {
        SimpleDateFormat("yyyyMMdd-HHmmss-SSS", Locale.US).parse(id)?.time ?: 0L
    }.getOrDefault(0L)
}
