// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.service

import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.graphics.PixelFormat
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Binder
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.provider.Settings
import android.util.Log
import android.view.Gravity
import android.view.WindowManager
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.LifecycleService
import com.m5dev.resaitrea.MainActivity
import com.m5dev.resaitrea.R
import com.m5dev.resaitrea.ReSaitreaApp
import com.m5dev.resaitrea.capture.RecordingJournalStore
import com.m5dev.resaitrea.capture.RecordingResult
import com.m5dev.resaitrea.capture.RecordingStats
import com.m5dev.resaitrea.capture.RecordingTarget
import com.m5dev.resaitrea.capture.RecordingTargets
import com.m5dev.resaitrea.capture.ScreenRecorder
import com.m5dev.resaitrea.core.RecordingNaming
import com.m5dev.resaitrea.core.RelayEndpoint
import com.m5dev.resaitrea.core.StatsFormat
import com.m5dev.resaitrea.core.recovery.JournalEntry
import com.m5dev.resaitrea.live.LiveStreamController
import com.m5dev.resaitrea.live.RelayStats
import com.m5dev.resaitrea.overlay.CountdownWindow
import com.m5dev.resaitrea.overlay.FacecamOverlay
import com.m5dev.resaitrea.overlay.FloatingPillView
import com.m5dev.resaitrea.overlay.ScreenBrushView
import com.m5dev.resaitrea.settings.AppSettings
import com.m5dev.resaitrea.settings.Prefs
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

enum class RecorderPhase { IDLE, COUNTDOWN, RECORDING, PAUSED, FINISHED, ERROR }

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
    /** Ticks left in the pre-roll countdown; null when no countdown runs. */
    val countdown: Int? = null,
    /** Something the user needs to know about overlays or the notification. */
    val warning: String? = null,
) {
    val isActive: Boolean
        get() = phase == RecorderPhase.RECORDING || phase == RecorderPhase.PAUSED ||
            phase == RecorderPhase.COUNTDOWN
}

/**
 * Foreground service that owns the capture session.
 *
 * It is the only component that touches `MediaProjection`, the codecs and the
 * overlays, so the activity can be destroyed (or never exist, when started from
 * the Quick Settings tile) without interrupting a recording.
 *
 * The 3-2-1 countdown runs here, not in the activity: capture must not begin
 * before the countdown ends, and the countdown has to be visible on whatever
 * screen the user switched to (an overlay window when permission exists, the
 * numbers mirrored to the in-app composable otherwise).
 */
class RecordingService : LifecycleService() {

    private val binder = LocalBinder()
    private val handler = Handler(Looper.getMainLooper())
    private val countdown = CountdownWindow(this)

    private val _status = MutableStateFlow(RecorderStatus())
    val status: StateFlow<RecorderStatus> = _status.asStateFlow()

    private var projection: MediaProjection? = null
    private var recorder: ScreenRecorder? = null
    private var target: RecordingTarget? = null
    private var journalId: String? = null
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

    override fun onCreate() {
        super.onCreate()
        // Runs on the first bind/tile start: journals left by a killed process.
        Thread({
            val outcomes = runCatching {
                RecordingRecovery.recover(this, Prefs.load(this).encoder.fps)
            }.getOrDefault(emptyList())
            val recovered = outcomes.count { it.ok }
            if (recovered > 0) {
                _status.value = _status.value.copy(
                    warning = "$recovered interrupted recording(s) were repaired",
                )
            }
        }, "rs-recovery").start()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        when (intent?.action) {
            ACTION_START -> startCapture(intent)
            ACTION_PAUSE -> pause()
            ACTION_RESUME -> resume()
            ACTION_STOP -> stopCapture(userInitiated = true)
            ACTION_TOGGLE_PAUSE -> togglePause()
            ACTION_CANCEL -> cancelCountdown()
            else -> Unit
        }
        return START_NOT_STICKY
    }

    // ---------------------------------------------------------------- capture

    private fun startCapture(intent: Intent) {
        if (recorder != null || _status.value.phase == RecorderPhase.COUNTDOWN) {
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

        val preRoll = intent.getIntExtra(EXTRA_COUNTDOWN, settings.countdownSeconds)
        if (preRoll > 0) beginCountdown(preRoll) else beginCapture()
    }

    /**
     * Shows 3-2-1 before anything is captured. The overlay window is used when
     * the user granted overlay access; the activity mirrors the same numbers
     * from [status] so the countdown is visible either way.
     */
    private fun beginCountdown(seconds: Int) {
        _status.value = _status.value.copy(
            phase = RecorderPhase.COUNTDOWN,
            countdown = seconds,
            error = null,
        )
        updateNotification()
        val overlayShown = countdown.start(
            seconds = seconds,
            onTick = { value -> _status.value = _status.value.copy(countdown = value) },
            onFinished = {
                _status.value = _status.value.copy(countdown = null)
                beginCapture()
            },
        )
        if (!overlayShown) runInAppCountdown(seconds)
    }

    private fun runInAppCountdown(remaining: Int) {
        if (remaining <= 0) {
            _status.value = _status.value.copy(countdown = null)
            beginCapture()
            return
        }
        handler.postDelayed({
            if (_status.value.phase != RecorderPhase.COUNTDOWN) return@postDelayed
            val next = remaining - 1
            _status.value = _status.value.copy(countdown = next.coerceAtLeast(0))
            runInAppCountdown(next)
        }, 1_000L)
    }

    private fun beginCapture() {
        val projection = projection ?: run {
            fail("screen capture permission was lost")
            return
        }
        val liveController = LiveStreamController()
        live = liveController
        var warning: String? = null
        if (settings.liveMode && settings.relayUrl.isNotBlank()) {
            val endpoint = RelayEndpoint.parse(settings.relayUrl, settings.relayToken).getOrNull()
            if (endpoint == null) {
                warning = "invalid relay URL; recording locally"
            } else {
                val error = liveController.attachRelay(endpoint, primary = true)
                if (error != null) {
                    warning = "live mode off: $error"
                    Log.w(TAG, "live mode disabled: $error")
                }
            }
        }

        val name = RecordingNaming.displayName(System.currentTimeMillis())
        val startedAt = System.currentTimeMillis()
        val recordingTarget = RecordingTargets.create(this, name, startedAt)
        val journal = JournalEntry(
            id = "rec-$startedAt",
            displayName = name,
            startedAtMs = startedAt,
            pendingUri = recordingTarget.pendingUri?.toString(),
            workingFile = recordingTarget.workingFile?.absolutePath,
        )
        RecordingJournalStore.write(this, journal)
        journalId = journal.id
        target = recordingTarget

        val recorder = ScreenRecorder(
            context = this,
            settings = settings.encoder,
            projection = projection,
            live = liveController,
            displayName = name,
            target = recordingTarget,
        )
        if (!recorder.start()) {
            RecordingJournalStore.remove(this, journal.id)
            recordingTarget.discard()
            target = null
            journalId = null
            liveController.close()
            live = null
            fail(getString(R.string.recording_failed))
            return
        }
        this.recorder = recorder
        running = true

        acquireWakeLock()
        val overlay = showOverlays()
        handler.post(ticker)
        _status.value = RecorderStatus(
            phase = RecorderPhase.RECORDING,
            warning = combine(warning, overlay),
            outputName = name,
            facecam = facecam?.isShowing == true,
            brush = brush != null,
        )
        updateNotification()
        Log.i(TAG, "recording started: $name")
    }

    /** Aborts the pre-roll countdown; nothing has been captured yet. */
    private fun cancelCountdown() {
        if (_status.value.phase != RecorderPhase.COUNTDOWN) return
        countdown.remove()
        projection?.unregisterCallback(projectionCallback)
        projection?.stop()
        projection = null
        _status.value = RecorderStatus()
        Log.i(TAG, "countdown cancelled")
        stopForegroundCompat()
        stopSelf()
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
            if (_status.value.phase == RecorderPhase.COUNTDOWN) {
                cancelCountdown()
            } else {
                countdown.remove()
                stopSelf()
            }
            return
        }
        handler.removeCallbacks(ticker)
        hideOverlays()

        val result = recorder.stop()
        this.recorder = null
        target = null
        // A take with samples but no finalised file is recoverable: the journal
        // stays so RecordingRecovery can rebuild it on the next launch.
        if (result.ok) {
            journalId?.let { RecordingJournalStore.remove(this, it) }
        } else if (result.frames > 0) {
            Log.w(TAG, "keeping journal $journalId; ${result.frames} samples are recoverable")
        } else {
            journalId?.let { RecordingJournalStore.remove(this, it) }
        }
        journalId = null

        live?.let { controller ->
            Log.i(TAG, "live stats: ${controller.statsSummary()}")
            controller.close()
        }
        live = null

        projection?.unregisterCallback(projectionCallback)
        projection?.stop()
        projection = null

        releaseWakeLock()
        running = false
        _status.value = _status.value.copy(
            phase = if (result.ok) RecorderPhase.FINISHED else RecorderPhase.ERROR,
            elapsedMs = result.durationMs,
            frames = result.frames,
            bytes = result.sizeBytes,
            lastResult = result,
            relay = RelayStats.Empty,
            error = result.error,
            countdown = null,
        )
        Log.i(TAG, "recording stopped (userInitiated=$userInitiated): ${result.displayName} " +
            "ok=${result.ok} error=${result.error}")
        stopForegroundCompat()
        stopSelf()
    }

    private fun fail(message: String) {
        running = false
        countdown.remove()
        _status.value = _status.value.copy(
            phase = RecorderPhase.ERROR,
            error = message,
            countdown = null,
        )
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

    private fun combine(first: String?, second: String?): String? = when {
        first == null -> second
        second == null -> first
        else -> "$first · $second"
    }

    // --------------------------------------------------------------- overlays

    /**
     * Adds every overlay the settings ask for and returns a warning when one
     * could not be shown. Failures are reported, never swallowed: a silent
     * `WindowManager` exception is why the pill sometimes never appeared.
     */
    private fun showOverlays(): String? {
        val manager = getSystemService(WindowManager::class.java)
        windowManager = manager
        val wantsOverlay = settings.floatingPill || settings.brush || settings.facecam
        if (wantsOverlay && !Settings.canDrawOverlays(this)) {
            Log.w(TAG, "overlay features are enabled but the permission is missing")
            return getString(R.string.permission_overlay_required)
        }
        var warning: String? = addPillIfRequested(manager)
        if (settings.brush) {
            setBrushEnabled(true)
            if (brush == null) {
                warning = combine(warning, "the screen brush could not be shown")
            }
        }
        if (settings.facecam) {
            setFacecamEnabled(true)
            if (facecam?.isShowing != true) {
                warning = combine(warning, "the facecam overlay could not be shown")
            }
        }
        return warning
    }

    private fun addPillIfRequested(manager: WindowManager?): String? {
        if (!settings.floatingPill) return null
        if (manager == null) return "the floating controls could not be shown"
        val view = FloatingPillView(this, pillCallbacks()).apply {
            recording = true
            paused = false
        }
        val params = pillLayoutParams()
        return try {
            manager.addView(view, params)
            pill = view
            pillParams = params
            view.addOnLayoutChangeListener { current, _, _, _, _, _, _, _, _ ->
                runCatching { manager.updateViewLayout(current, params) }
            }
            null
        } catch (error: Exception) {
            Log.e(TAG, "cannot add the floating pill", error)
            // One retry on a later frame: the window token can be missing right
            // after the foreground service starts.
            handler.postDelayed({
                if (pill == null && _status.value.isActive) addPillRetry(manager)
            }, 400L)
            getString(R.string.pill_failed, error.message ?: error.javaClass.simpleName)
        }
    }

    private fun addPillRetry(manager: WindowManager) {
        val view = FloatingPillView(this, pillCallbacks()).apply {
            recording = true
            paused = _status.value.phase == RecorderPhase.PAUSED
        }
        val params = pillLayoutParams()
        try {
            manager.addView(view, params)
            pill = view
            pillParams = params
            _status.value = _status.value.copy(warning = null)
            Log.i(TAG, "floating pill attached on retry")
        } catch (error: Exception) {
            Log.e(TAG, "floating pill retry failed", error)
        }
    }

    private fun pillCallbacks() = object : FloatingPillView.Callbacks {
        override fun onTogglePause() = togglePause()

        override fun onStop() = stopCapture(userInitiated = true)

        override fun onToggleBrush(active: Boolean) = setBrushEnabled(active)

        override fun onToggleFacecam(active: Boolean) = setFacecamEnabled(active)
    }

    private fun pillLayoutParams() = WindowManager.LayoutParams(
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
                Log.e(TAG, "cannot add the screen brush", error)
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
            if (overlay.show(settings.facecamPercent)) {
                facecam = overlay
            } else {
                Log.w(TAG, "the facecam overlay was refused")
            }
        } else {
            facecam?.hide()
            facecam = null
        }
        pill?.facecamActive = facecam?.isShowing == true
        _status.value = _status.value.copy(facecam = facecam?.isShowing == true)
    }

    private fun hideOverlays() {
        countdown.remove()
        val manager = windowManager
        brush?.let { view -> runCatching { manager?.removeView(view) } }
        brush = null
        pill?.let { view -> runCatching { manager?.removeView(view) } }
        pill = null
        facecam?.hide()
        facecam = null
    }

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
        val title = when {
            status.countdown != null ->
                getString(R.string.notification_countdown, status.countdown ?: 0)
            paused -> getString(R.string.notification_recording_paused)
            else -> getString(R.string.notification_recording_title)
        }
        val text = buildString {
            append(StatsFormat.mmss(status.elapsedMs))
            append(" · ")
            append(StatsFormat.humanBytes(status.bytes))
            if (status.relay != RelayStats.Empty) {
                append(" · live ")
                append(StatsFormat.humanCount(status.relay.sent))
                append(" pkt")
            }
            status.warning?.let {
                append(" · ")
                append(it)
            }
        }
        return NotificationCompat.Builder(this, ReSaitreaApp.CHANNEL_RECORDING)
            .setContentTitle(title)
            .setContentText(text)
            .setStyle(NotificationCompat.BigTextStyle().bigText(text))
            .setSmallIcon(R.drawable.ic_tile_record)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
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
        if (!notificationsVisible()) {
            Log.w(TAG, "POST_NOTIFICATIONS is denied; the recording notification is hidden")
        }
        manager.notify(ReSaitreaApp.NOTIFICATION_ID, buildNotification())
    }

    /**
     * On Android 13+ the notification is only drawn when the user allowed it.
     * Checking here turns "the notification never appeared" into a warning the
     * UI can show instead of a silent no-op.
     */
    private fun notificationsVisible(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) return true
        val manager = getSystemService(NotificationManager::class.java) ?: return false
        if (!manager.areNotificationsEnabled()) return false
        val channel = manager.getNotificationChannel(ReSaitreaApp.CHANNEL_RECORDING)
        return channel == null || channel.importance != NotificationManager.IMPORTANCE_NONE
    }

    private fun startForegroundCompat() {
        ReSaitreaApp.ensureChannel(this)
        val types = mutableListOf<Int>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            types.add(ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R &&
                granted(android.Manifest.permission.RECORD_AUDIO)
            ) {
                types.add(ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && settings.facecam &&
                granted(android.Manifest.permission.CAMERA)
            ) {
                // CameraX runs inside this service; without the camera type
                // Android 14+ throws as soon as the camera is opened.
                types.add(ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
            }
        }
        val notification = buildNotification()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val mask = types.fold(0) { acc, value -> acc or value }
                startForeground(ReSaitreaApp.NOTIFICATION_ID, notification, mask)
            } else {
                startForeground(ReSaitreaApp.NOTIFICATION_ID, notification)
            }
        } catch (error: Exception) {
            Log.e(TAG, "startForeground failed", error)
            _status.value = _status.value.copy(
                warning = "the recorder could not run in the background: ${error.message}",
            )
        }
        if (!notificationsVisible()) {
            _status.value = _status.value.copy(
                warning = combine(
                    _status.value.warning,
                    getString(R.string.permission_notifications_required),
                ),
            )
        }
    }

    private fun granted(permission: String): Boolean =
        ContextCompat.checkSelfPermission(this, permission) == PackageManager.PERMISSION_GRANTED

    private fun stopForegroundCompat() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
    }

    // ------------------------------------------------------------------ power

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
        val current = recorder
        if (current != null) {
            val result = current.stop()
            recorder = null
            target = null
            if (result.ok) {
                journalId?.let { RecordingJournalStore.remove(this, it) }
            } else {
                Log.w(TAG, "service destroyed mid-take; keeping the journal for recovery")
            }
        } else {
            target?.discard()
            target = null
            journalId?.let { RecordingJournalStore.remove(this, it) }
        }
        journalId = null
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
        const val ACTION_CANCEL = "com.m5dev.resaitrea.action.CANCEL"
        const val EXTRA_RESULT_CODE = "result_code"
        const val EXTRA_RESULT_DATA = "result_data"
        const val EXTRA_COUNTDOWN = "countdown_seconds"

        /** Read by the Quick Settings tile, which cannot bind to the service. */
        @Volatile
        var running: Boolean = false
            private set

        fun startIntent(
            context: Context,
            resultCode: Int,
            data: Intent,
            settings: AppSettings,
            countdownSeconds: Int = settings.countdownSeconds,
        ): Intent {
            Prefs.save(context, settings)
            return Intent(context, RecordingService::class.java).apply {
                action = ACTION_START
                putExtra(EXTRA_RESULT_CODE, resultCode)
                putExtra(EXTRA_RESULT_DATA, data)
                putExtra(EXTRA_COUNTDOWN, countdownSeconds)
            }
        }

        fun command(context: Context, action: String) {
            val intent = Intent(context, RecordingService::class.java).setAction(action)
            context.startService(intent)
        }
    }
}
