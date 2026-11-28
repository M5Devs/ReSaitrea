// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.service

import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Binder
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.Log
import android.view.Gravity
import android.view.WindowManager
import androidx.core.app.NotificationCompat
import androidx.lifecycle.LifecycleService
import com.m5dev.resaitrea.MainActivity
import com.m5dev.resaitrea.R
import com.m5dev.resaitrea.ReSaitreaApp
import com.m5dev.resaitrea.capture.RecordingResult
import com.m5dev.resaitrea.capture.RecordingStats
import com.m5dev.resaitrea.capture.ScreenRecorder
import com.m5dev.resaitrea.core.RecordingNaming
import com.m5dev.resaitrea.core.RelayEndpoint
import com.m5dev.resaitrea.core.StatsFormat
import com.m5dev.resaitrea.live.LiveStreamController
import com.m5dev.resaitrea.live.RelayStats
import com.m5dev.resaitrea.overlay.FacecamOverlay
import com.m5dev.resaitrea.overlay.FloatingPillView
import com.m5dev.resaitrea.overlay.ScreenBrushView
import com.m5dev.resaitrea.settings.AppSettings
import com.m5dev.resaitrea.settings.Prefs
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

enum class RecorderPhase { IDLE, RECORDING, PAUSED, FINISHED, ERROR }

data class RecorderStatus(
    val phase: RecorderPhase = RecorderPhase.IDLE,
    val elapsedMs: Long = 0,
    val frames: Long = 0,
    val bytes: Long = 0,
    val relay: RelayStats = RelayStats.Empty,
    val relayError: String? = null,
    val internalAudio: Boolean = false,
    val facecam: Boolean = false,
    val brush: Boolean = false,
    val error: String? = null,
    val lastResult: RecordingResult? = null,
    val outputName: String? = null,
) {
    val isActive: Boolean get() = phase == RecorderPhase.RECORDING || phase == RecorderPhase.PAUSED
}

/**
 * Foreground service that owns the capture session.
 *
 * It is the only component that touches `MediaProjection`, the codecs and the
 * overlays, so the activity can be destroyed (or never exist, when started from
 * the Quick Settings tile) without interrupting a recording.
 */
class RecordingService : LifecycleService() {

    private val binder = LocalBinder()
    private val handler = Handler(Looper.getMainLooper())

    private val _status = MutableStateFlow(RecorderStatus())
    val status: StateFlow<RecorderStatus> = _status.asStateFlow()

    private var projection: MediaProjection? = null
    private var recorder: ScreenRecorder? = null
    private var live: LiveStreamController? = null
    private var settings: AppSettings = AppSettings()
    private var wakeLock: PowerManager.WakeLock? = null

    private var windowManager: WindowManager? = null
    private var pill: FloatingPillView? = null
    private var pillParams: WindowManager.LayoutParams? = null
    private var brush: ScreenBrushView? = null
    private var brushParams: WindowManager.LayoutParams? = null
    private var facecam: FacecamOverlay? = null

    private val ticker = object : Runnable {
        override fun run() {
            refreshStatus()
            if (recorder != null) {
                handler.postDelayed(this, TICK_MS)
            }
        }
    }

    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            Log.i(TAG, "MediaProjection revoked by the system")
            stopCapture(userInitiated = false)
        }
    }

    inner class LocalBinder : Binder() {
        fun service(): RecordingService = this@RecordingService
    }

    override fun onBind(intent: Intent): IBinder {
        super.onBind(intent)
        return binder
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        when (intent?.action) {
            ACTION_START -> startCapture(intent)
            ACTION_PAUSE -> pause()
            ACTION_RESUME -> resume()
            ACTION_STOP -> stopCapture(userInitiated = true)
            ACTION_TOGGLE_PAUSE -> togglePause()
            else -> Unit
        }
        return START_NOT_STICKY
    }

    // ---------------------------------------------------------------- capture

    private fun startCapture(intent: Intent) {
        if (recorder != null) {
            Log.i(TAG, "already recording, ignoring start")
            return
        }
        val resultCode = intent.getIntExtra(EXTRA_RESULT_CODE, 0)
        @Suppress("DEPRECATION")
        val resultData: Intent? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(EXTRA_RESULT_DATA, Intent::class.java)
        } else {
            intent.getParcelableExtra(EXTRA_RESULT_DATA)
        }
        if (resultData == null) {
            fail("missing screen capture permission")
            return
        }

        settings = Prefs.load(this)
        startForegroundCompat()

        val manager = getSystemService(MediaProjectionManager::class.java)
        val projection = try {
            manager.getMediaProjection(resultCode, resultData)
        } catch (error: Exception) {
            Log.e(TAG, "getMediaProjection failed", error)
            null
        }
        if (projection == null) {
            fail("screen capture permission was not granted")
            return
        }
        projection.registerCallback(projectionCallback, handler)
        this.projection = projection

        val liveController = LiveStreamController()
        live = liveController
        var relayError: String? = null
        if (settings.liveMode && settings.relayUrl.isNotBlank()) {
            val endpoint = RelayEndpoint.parse(settings.relayUrl, settings.relayToken).getOrNull()
            if (endpoint == null) {
                relayError = "invalid relay URL"
            } else {
                val error = liveController.attachRelay(endpoint, primary = true)
                if (error != null) {
                    relayError = error
                    Log.w(TAG, "live mode disabled: $error")
                }
            }
        }

        val name = RecordingNaming.displayName(System.currentTimeMillis())
        val recorder = ScreenRecorder(
            context = this,
            settings = settings.encoder,
            projection = projection,
            live = liveController,
            displayName = name,
        )
        if (!recorder.start()) {
            liveController.close()
            live = null
            fail(getString(R.string.recording_failed))
            projection.unregisterCallback(projectionCallback)
            projection.stop()
            this.projection = null
            return
        }
        this.recorder = recorder
        running = true

        acquireWakeLock()
        showOverlays()
        handler.post(ticker)
        _status.value = RecorderStatus(
            phase = RecorderPhase.RECORDING,
            relayError = relayError,
            outputName = name,
            facecam = facecam?.isShowing == true,
            brush = brush != null,
        )
        updateNotification()
        Log.i(TAG, "recording started: $name")
    }

    fun pause() {
        val recorder = recorder ?: return
        recorder.pause()
        _status.value = _status.value.copy(phase = RecorderPhase.PAUSED)
        pill?.paused = true
        updateNotification()
    }

    fun resume() {
        val recorder = recorder ?: return
        recorder.resume()
        _status.value = _status.value.copy(phase = RecorderPhase.RECORDING)
        pill?.paused = false
        updateNotification()
    }

    fun togglePause() {
        if (recorder == null) return
        if (_status.value.phase == RecorderPhase.PAUSED) resume() else pause()
    }

    fun stopCapture(userInitiated: Boolean) {
        val recorder = recorder
        if (recorder == null) {
            stopSelf()
            return
        }
        handler.removeCallbacks(ticker)
        hideOverlays()

        val result = recorder.stop()
        this.recorder = null

        live?.let { controller ->
            val summary = controller.statsSummary()
            Log.i(TAG, "live stats: $summary")
            controller.close()
        }
        live = null

        projection?.unregisterCallback(projectionCallback)
        projection?.stop()
        projection = null

        releaseWakeLock()
        running = false
        _status.value = _status.value.copy(
            phase = RecorderPhase.FINISHED,
            elapsedMs = result.durationMs,
            frames = result.frames,
            bytes = result.sizeBytes,
            lastResult = result,
            relay = RelayStats.Empty,
        )
        Log.i(TAG, "recording stopped (userInitiated=$userInitiated): ${result.displayName}")
        stopForegroundCompat()
        stopSelf()
    }

    private fun fail(message: String) {
        running = false
        _status.value = _status.value.copy(phase = RecorderPhase.ERROR, error = message)
        Log.e(TAG, "recording failed: $message")
        stopForegroundCompat()
        stopSelf()
    }

    private fun refreshStatus() {
        val recorder = recorder ?: return
        val stats: RecordingStats = recorder.stats()
        _status.value = _status.value.copy(
            phase = if (stats.paused) RecorderPhase.PAUSED else RecorderPhase.RECORDING,
            elapsedMs = stats.elapsedMs,
            frames = stats.frames,
            bytes = stats.bytes,
            relay = stats.relay,
            internalAudio = stats.internalAudio,
        )
        pill?.apply {
            elapsedMs = stats.elapsedMs
            paused = stats.paused
            recording = true
            invalidate()
        }
        updateNotification()
    }

    // --------------------------------------------------------------- overlays

    private fun showOverlays() {
        val manager = getSystemService(WindowManager::class.java)
        windowManager = manager
        if (settings.floatingPill && canDrawOverlays()) {
            addPill(manager)
        }
        if (settings.brush && canDrawOverlays()) {
            setBrushEnabled(true)
        }
        if (settings.facecam) {
            val overlay = FacecamOverlay(this)
            if (overlay.show(settings.facecamPercent)) {
                facecam = overlay
            }
        }
    }

    private fun addPill(manager: WindowManager) {
        val view = FloatingPillView(this, object : FloatingPillView.Callbacks {
            override fun onTogglePause() = togglePause()

            override fun onStop() = stopCapture(userInitiated = true)

            override fun onToggleBrush(active: Boolean) = setBrushEnabled(active)

            override fun onToggleFacecam(active: Boolean) = setFacecamEnabled(active)
        }).apply {
            recording = true
            paused = false
        }
        val params = WindowManager.LayoutParams(
            WindowManager.LayoutParams.WRAP_CONTENT,
            WindowManager.LayoutParams.WRAP_CONTENT,
            WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS,
            PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = Gravity.TOP or Gravity.START
            x = (16 * resources.displayMetrics.density).toInt()
            y = (resources.displayMetrics.heightPixels * 0.45f).toInt()
        }
        try {
            manager.addView(view, params)
            pill = view
            pillParams = params
            // The pill grows when expanded; keep the window in sync.
            view.addOnLayoutChangeListener { current, _, _, _, _, _, _, _, _ ->
                runCatching { manager.updateViewLayout(current, params) }
            }
        } catch (error: Exception) {
            Log.w(TAG, "cannot add the floating pill", error)
        }
    }

    fun setBrushEnabled(enabled: Boolean) {
        val manager = windowManager ?: return
        if (enabled && brush == null) {
            val view = ScreenBrushView(this)
            val params = WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                    WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
                PixelFormat.TRANSLUCENT,
            )
            try {
                manager.addView(view, params)
                brush = view
                brushParams = params
            } catch (error: Exception) {
                Log.w(TAG, "cannot add the screen brush", error)
            }
        } else if (!enabled) {
            brush?.let { view -> runCatching { manager.removeView(view) } }
            brush = null
            brushParams = null
        }
        pill?.brushActive = brush != null
        _status.value = _status.value.copy(brush = brush != null)
    }

    private fun setFacecamEnabled(enabled: Boolean) {
        if (enabled) {
            if (facecam?.isShowing == true) return
            val overlay = FacecamOverlay(this)
            if (overlay.show(settings.facecamPercent)) facecam = overlay
        } else {
            facecam?.hide()
            facecam = null
        }
        pill?.facecamActive = facecam?.isShowing == true
        _status.value = _status.value.copy(facecam = facecam?.isShowing == true)
    }

    private fun hideOverlays() {
        val manager = windowManager
        brush?.let { view -> runCatching { manager?.removeView(view) } }
        brush = null
        pill?.let { view -> runCatching { manager?.removeView(view) } }
        pill = null
        facecam?.hide()
        facecam = null
    }

    private fun canDrawOverlays(): Boolean = android.provider.Settings.canDrawOverlays(this)

    // ----------------------------------------------------------- notification

    private fun buildNotification(): Notification {
        val status = _status.value
        val open = PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val stop = PendingIntent.getService(
            this,
            1,
            Intent(this, RecordingService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val toggle = PendingIntent.getService(
            this,
            2,
            Intent(this, RecordingService::class.java).setAction(ACTION_TOGGLE_PAUSE),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val paused = status.phase == RecorderPhase.PAUSED
        val text = buildString {
            append(StatsFormat.mmss(status.elapsedMs))
            append(" · ")
            append(StatsFormat.humanBytes(status.bytes))
            if (status.relay != RelayStats.Empty) {
                append(" · live ")
                append(StatsFormat.humanCount(status.relay.sent))
                append(" pkt")
            }
        }
        return NotificationCompat.Builder(this, ReSaitreaApp.CHANNEL_RECORDING)
            .setContentTitle(
                getString(
                    if (paused) R.string.notification_recording_paused
                    else R.string.notification_recording_title,
                ),
            )
            .setContentText(text)
            .setSmallIcon(R.drawable.ic_tile_record)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .addAction(
                0,
                getString(if (paused) R.string.action_resume else R.string.action_pause),
                toggle,
            )
            .addAction(0, getString(R.string.action_stop), stop)
            .build()
    }

    private fun updateNotification() {
        if (!_status.value.isActive) return
        val manager = getSystemService(NotificationManager::class.java) ?: return
        manager.notify(ReSaitreaApp.NOTIFICATION_ID, buildNotification())
    }

    private fun startForegroundCompat() {
        val types = mutableListOf<Int>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            types.add(ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION)
            if (androidx.core.content.ContextCompat.checkSelfPermission(
                    this,
                    android.Manifest.permission.RECORD_AUDIO,
                ) == android.content.pm.PackageManager.PERMISSION_GRANTED
            ) {
                types.add(ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE)
            }
        }
        val notification = buildNotification()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            // Android 14 requires an explicit type and a prior "while in use"
            // consent for the microphone and camera.
            val typeMask = types.fold(0) { acc, value -> acc or value }
            startForeground(ReSaitreaApp.NOTIFICATION_ID, notification, typeMask)
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(
                ReSaitreaApp.NOTIFICATION_ID,
                notification,
                types.fold(0) { acc, value -> acc or value },
            )
        } else {
            startForeground(ReSaitreaApp.NOTIFICATION_ID, notification)
        }
    }

    private fun stopForegroundCompat() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
    }

    // ---------------------------------------------------------------- power

    private fun acquireWakeLock() {
        if (wakeLock != null) return
        val power = getSystemService(PowerManager::class.java) ?: return
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "ReSaitrea:capture").apply {
            setReferenceCounted(false)
            acquire(MAX_WAKE_MS)
        }
    }

    private fun releaseWakeLock() {
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
    }

    override fun onDestroy() {
        handler.removeCallbacks(ticker)
        hideOverlays()
        recorder?.stop()
        recorder = null
        live?.close()
        live = null
        projection?.stop()
        projection = null
        releaseWakeLock()
        running = false
        super.onDestroy()
    }

    companion object {
        private const val TAG = "ReSaitreaService"
        private const val TICK_MS = 500L
        private const val MAX_WAKE_MS = 6 * 60 * 60 * 1000L

        const val ACTION_START = "com.m5dev.resaitrea.action.START"
        const val ACTION_STOP = "com.m5dev.resaitrea.action.STOP"
        const val ACTION_PAUSE = "com.m5dev.resaitrea.action.PAUSE"
        const val ACTION_RESUME = "com.m5dev.resaitrea.action.RESUME"
        const val ACTION_TOGGLE_PAUSE = "com.m5dev.resaitrea.action.TOGGLE_PAUSE"
        const val EXTRA_RESULT_CODE = "result_code"
        const val EXTRA_RESULT_DATA = "result_data"

        /** Read by the Quick Settings tile, which cannot bind to the service. */
        @Volatile
        var running: Boolean = false
            private set

        fun startIntent(
            context: Context,
            resultCode: Int,
            data: Intent,
            settings: AppSettings,
        ): Intent {
            Prefs.save(context, settings)
            return Intent(context, RecordingService::class.java).apply {
                action = ACTION_START
                putExtra(EXTRA_RESULT_CODE, resultCode)
                putExtra(EXTRA_RESULT_DATA, data)
            }
        }

        fun command(context: Context, action: String) {
            val intent = Intent(context, RecordingService::class.java).setAction(action)
            context.startService(intent)
        }
    }
}
