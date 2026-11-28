// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.live

import android.util.Log
import java.nio.ByteBuffer

/**
 * The only place that talks to `libresaitrea_jni.so`.
 *
 * Every method is a thin call into the C ABI (`core/include/resaitrea/c_api.h`),
 * so the transport, scheduler and wire protocol stay in the shared core and the
 * Kotlin side only decides *what* gets published.
 */
object HubNative {
    private const val TAG = "ReSaitreaHub"

    val isAvailable: Boolean = try {
        System.loadLibrary("resaitrea_jni")
        true
    } catch (error: UnsatisfiedLinkError) {
        Log.e(TAG, "native library unavailable", error)
        false
    }

    external fun nativeVersion(): String

    /** 1 when the core was built with a TLS backend, so `wss://` relays work. */
    external fun nativeSupportsTls(): Boolean

    external fun nativeCreateHub(
        highWatermark: Int,
        criticalWatermark: Int,
        lowWatermark: Int,
        dropBFrames: Boolean,
    ): Long

    external fun nativeDestroyHub(handle: Long)

    /**
     * Publishes one encoded frame without copying it.
     *
     * [releaser] owns the codec buffer: the core keeps the pointer alive and
     * calls `releaser.release()` once the last sink is done with the frame, so
     * the caller must not release it again when this returns a non-zero status.
     * Returns 0 (`RS_OK`) on success, a negative status otherwise.
     */
    external fun nativePublish(
        handle: Long,
        buffer: ByteBuffer,
        offset: Int,
        size: Int,
        streamIndex: Int,
        ptsUs: Long,
        dtsUs: Long,
        flags: Int,
        video: Boolean,
        releaser: CodecBufferReleaser?,
    ): Int

    /** Copies `payload` into the hub; used for small frames such as AAC. */
    external fun nativePublishCopy(
        handle: Long,
        payload: ByteArray,
        streamIndex: Int,
        ptsUs: Long,
        dtsUs: Long,
        flags: Int,
        video: Boolean,
    ): Int

    external fun nativeAttachRelay(
        handle: Long,
        url: String,
        token: String?,
        maxQueue: Int,
        primary: Boolean,
    ): Long

    external fun nativeDetachRelay(handle: Long, sink: Long): Int

    /** Fills `[connected, enqueued, sent, failed, dropped, queue, peakQueue]`. */
    external fun nativeRelayStats(handle: Long, sink: Long, out: LongArray): Boolean

    external fun nativeLastError(handle: Long): String

    external fun nativeSinkCount(handle: Long): Int

    fun version(): String = if (isAvailable) nativeVersion() else "unavailable"

    /**
     * True when this APK can reach `wss://` relays (TLS compiled into the
     * native core). The Android build fails at configure time without TLS, so
     * this is only false on an unexpected, mis-built library.
     */
    val supportsTls: Boolean = try {
        isAvailable && nativeSupportsTls()
    } catch (error: UnsatisfiedLinkError) {
        Log.e(TAG, "nativeSupportsTls unavailable", error)
        false
    }
}

/** Returns a MediaCodec output buffer to the codec once nobody else needs it. */
fun interface CodecBufferReleaser {
    fun release()
}

/** One live-mode attachment: the relay URL plus the sink handle the core gave us. */
data class RelayAttachment(val handle: Long, val sinkHandle: Long)

/** Snapshot of the tunnel counters shown in the UI. */
data class RelayStats(
    val connected: Boolean = false,
    val enqueued: Long = 0,
    val sent: Long = 0,
    val failed: Long = 0,
    val dropped: Long = 0,
    val queueDepth: Long = 0,
    val peakQueueDepth: Long = 0,
) {
    companion object {
        val Empty = RelayStats()
    }
}
