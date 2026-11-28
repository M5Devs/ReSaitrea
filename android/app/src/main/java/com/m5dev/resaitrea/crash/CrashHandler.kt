// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.crash

import android.content.Context
import android.os.Build
import android.util.Log
import com.m5dev.resaitrea.BuildConfig
import com.m5dev.resaitrea.core.CrashReport
import com.m5dev.resaitrea.core.CrashReportStore
import com.m5dev.resaitrea.core.Redactor
import com.m5dev.resaitrea.live.HubNative
import com.m5dev.resaitrea.settings.Prefs
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Captures uncaught exceptions so the user can hand over a useful report.
 *
 * Nothing is uploaded. A crash is written to internal storage (redacted), the
 * process still dies, and the next launch offers the report in a sheet with
 * Send / Copy / Dismiss. Chaining to the platform handler keeps the device log
 * and the Play Console report intact.
 */
object CrashHandler {
    private const val TAG = "ReSaitreaCrash"

    /** Directory under `filesDir`; exposed so the UI and tests use one path. */
    fun directory(context: Context): File = File(context.filesDir, "crashes")

    private val installed = AtomicBoolean(false)

    /**
     * Installs the handler once per process. A second call is a no-op, so
     * `Application.onCreate` can call it unconditionally.
     */
    fun install(context: Context, nativeErrorProvider: () -> String? = { null }) {
        if (!installed.compareAndSet(false, true)) return
        val appContext = context.applicationContext
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            try {
                val report = CrashReportStore.build(
                    throwable = throwable,
                    capturedAt = System.currentTimeMillis(),
                    appVersion = "${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})",
                    deviceSummary = deviceSummary(),
                    nativeLastError = nativeErrorProvider(),
                    extraContext = mapOf(
                        "thread" to thread.name,
                        "relay" to relaySnapshot(appContext),
                    ),
                )
                CrashReportStore.save(directory(appContext), report)
                Log.e(TAG, "crash recorded as ${report.id}")
            } catch (secondary: Throwable) {
                Log.e(TAG, "cannot record the crash", secondary)
            }
            // Keep the platform behaviour (logcat, Play Console, system dialog).
            if (previous != null) {
                previous.uncaughtException(thread, throwable)
            } else {
                android.os.Process.killProcess(android.os.Process.myPid())
            }
        }
    }

    /** The report the sheet should offer, or null when there is none. */
    fun pending(context: Context): CrashReport? = CrashReportStore.latest(directory(context))

    fun dismiss(context: Context, id: String) = CrashReportStore.delete(directory(context), id)

    fun clear(context: Context) = CrashReportStore.clear(directory(context))

    /** One-line device summary: what a maintainer filters reports by. */
    fun deviceSummary(): String = listOf(
        "android=${Build.VERSION.RELEASE} (sdk ${Build.VERSION.SDK_INT})",
        "model=${Build.MANUFACTURER} ${Build.MODEL}",
        "abi=${Build.SUPPORTED_ABIS.firstOrNull() ?: "unknown"}",
        "core=${HubNative.version()}",
        "tls=${HubNative.supportsTls}",
    ).joinToString(", ")

    /**
     * The first thing asked about a streaming crash: which relay, and was the
     * tunnel healthy. The token is kept out on purpose; the URL still goes
     * through the redactor because it can carry one in the query string.
     */
    private fun relaySnapshot(context: Context): String = runCatching {
        val settings = Prefs.load(context)
        "url=${Redactor.redactUrl(settings.relayUrl.ifBlank { "unset" })}" +
            ", live=${settings.liveMode}"
    }.getOrDefault("unavailable")
}
