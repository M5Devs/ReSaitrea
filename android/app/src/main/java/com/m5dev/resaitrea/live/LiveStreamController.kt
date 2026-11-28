// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.live

import android.util.Log
import com.m5dev.resaitrea.core.RelayEndpoint
import com.m5dev.resaitrea.core.StatsFormat
import java.util.concurrent.atomic.AtomicLong

/**
 * Owns the `rs_hub` used by a recording: every encoded frame goes into the hub,
 * and the hub fans it out to the local recorder sink and (in live mode) to the
 * relay tunnel.
 *
 * The hub is created once per recording even when live mode is off: publishing
 * through it keeps one code path, and the scheduler is what decides whether a
 * slow relay may shed B-frames.
 */
class LiveStreamController(
    highWatermark: Int = DEFAULT_HIGH_WATERMARK,
    criticalWatermark: Int = DEFAULT_CRITICAL_WATERMARK,
    lowWatermark: Int = DEFAULT_LOW_WATERMARK,
    dropBFrames: Boolean = true,
) {
    private val hub: Long
    private var relaySink: Long = 0
    private val published = AtomicLong()
    private val publishFailures = AtomicLong()

    val isAvailable: Boolean get() = hub != 0L
    val framesPublished: Long get() = published.get()
    val publishFailureCount: Long get() = publishFailures.get()

    init {
        hub = if (HubNative.isAvailable) {
            HubNative.nativeCreateHub(highWatermark, criticalWatermark, lowWatermark, dropBFrames)
        } else {
            0L
        }
        if (hub == 0L) {
            Log.w(TAG, "hub unavailable, frames will only be muxed locally")
        }
    }

    /**
     * Publishes a frame borrowed from MediaCodec.
     *
     * Returns true when the core took ownership of the codec buffer (which it
     * releases once every sink is done); the caller must then not release it.
     */
    fun publish(
        source: java.nio.ByteBuffer,
        offset: Int,
        size: Int,
        streamIndex: Int,
        ptsUs: Long,
        dtsUs: Long,
        keyframe: Boolean,
        bframe: Boolean,
        video: Boolean,
        releaser: CodecBufferReleaser,
    ): Boolean {
        if (hub == 0L) return false
        var flags = 0
        if (keyframe) flags = flags or FLAG_KEYFRAME
        if (bframe) flags = flags or FLAG_BFRAME
        val status = HubNative.nativePublish(
            hub,
            source,
            offset,
            size,
            streamIndex,
            ptsUs,
            dtsUs,
            flags,
            video,
            releaser,
        )
        if (status == 0) {
            published.incrementAndGet()
            return true
        }
        publishFailures.incrementAndGet()
        return false
    }

    /** Publishes a copied frame; used for audio, where the codec reuses buffers. */
    fun publishCopy(
        payload: ByteArray,
        streamIndex: Int,
        ptsUs: Long,
        keyframe: Boolean,
        video: Boolean,
    ): Boolean {
        if (hub == 0L || payload.isEmpty()) return false
        var flags = 0
        if (keyframe) flags = flags or FLAG_KEYFRAME
        val status = HubNative.nativePublishCopy(
            hub, payload, streamIndex, ptsUs, ptsUs, flags, video,
        )
        if (status == 0) {
            published.incrementAndGet()
            return true
        }
        publishFailures.incrementAndGet()
        return false
    }

    /** Attaches the relay tunnel. Returns null when the endpoint is unusable. */
    fun attachRelay(endpoint: RelayEndpoint, primary: Boolean = true): String? {
        if (hub == 0L) return "native core unavailable"
        detachRelay()
        val sink = HubNative.nativeAttachRelay(
            hub,
            endpoint.connectUrl,
            null, // the token already travels in the query string
            DEFAULT_QUEUE,
            primary,
        )
        if (sink <= 0L) {
            val error = HubNative.nativeLastError(hub).ifEmpty { "relay refused" }
            Log.w(TAG, "attach ${endpoint.redacted} failed: $error")
            return error
        }
        relaySink = sink
        Log.i(TAG, "relay attached: ${endpoint.redacted}")
        return null
    }

    fun detachRelay() {
        if (hub != 0L && relaySink != 0L) {
            HubNative.nativeDetachRelay(hub, relaySink)
        }
        relaySink = 0L
    }

    val isRelayAttached: Boolean get() = relaySink != 0L

    fun relayStats(): RelayStats {
        if (hub == 0L || relaySink == 0L) return RelayStats.Empty
        val values = LongArray(7)
        if (!HubNative.nativeRelayStats(hub, relaySink, values)) return RelayStats.Empty
        return RelayStats(
            connected = values[0] == 1L,
            enqueued = values[1],
            sent = values[2],
            failed = values[3],
            dropped = values[4],
            queueDepth = values[5],
            peakQueueDepth = values[6],
        )
    }

    fun statsSummary(): String {
        val stats = relayStats()
        return StatsFormat.liveSummary(stats.sent, stats.dropped, stats.queueDepth)
    }

    fun lastError(): String = if (hub == 0L) "" else HubNative.nativeLastError(hub)

    fun close() {
        detachRelay()
        if (hub != 0L) {
            HubNative.nativeDestroyHub(hub)
        }
    }

    companion object {
        private const val TAG = "ReSaitreaLive"

        // Queue depths in packets: ~30 queued frames is a second of latency at
        // 30 fps, which is when shedding B-frames on the relay becomes worth it.
        const val DEFAULT_HIGH_WATERMARK = 30
        const val DEFAULT_CRITICAL_WATERMARK = 120
        const val DEFAULT_LOW_WATERMARK = 5
        const val DEFAULT_QUEUE = 256

        const val FLAG_KEYFRAME = 1
        const val FLAG_BFRAME = 2
    }
}
