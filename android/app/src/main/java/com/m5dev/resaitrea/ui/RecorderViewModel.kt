// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.net.Uri
import android.os.IBinder
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.m5dev.resaitrea.capture.RecordingResult
import com.m5dev.resaitrea.core.CountdownState
import com.m5dev.resaitrea.core.EncoderSettings
import com.m5dev.resaitrea.core.RelayEndpoint
import com.m5dev.resaitrea.service.RecorderStatus
import com.m5dev.resaitrea.service.RecordingService
import com.m5dev.resaitrea.settings.AppSettings
import com.m5dev.resaitrea.settings.Prefs
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

/**
 * UI state for the recorder screen.
 *
 * The service owns the capture; this view model binds to it, mirrors its status
 * and keeps the settings the user edits, so rotating the phone or leaving the
 * screen does not disturb a running take.
 */
class RecorderViewModel(application: Application) : AndroidViewModel(application) {

    private val _settings = MutableStateFlow(Prefs.load(application))
    val settings: StateFlow<AppSettings> = _settings.asStateFlow()

    private val _status = MutableStateFlow(RecorderStatus())
    val status: StateFlow<RecorderStatus> = _status.asStateFlow()

    private val _countdown = MutableStateFlow<Int?>(null)
    val countdown: StateFlow<Int?> = _countdown.asStateFlow()

    private val _recordings = MutableStateFlow<List<RecordingItem>>(emptyList())
    val recordings: StateFlow<List<RecordingItem>> = _recordings.asStateFlow()

    private val _message = MutableStateFlow<String?>(null)
    val message: StateFlow<String?> = _message.asStateFlow()

    private var service: RecordingService? = null
    private var bound = false
    private var statusJob: Job? = null
    private var countdownJob: Job? = null

    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
            val local = (binder as? RecordingService.LocalBinder)?.service() ?: return
            service = local
            bound = true
            statusJob?.cancel()
            statusJob = viewModelScope.launch {
                local.status.collect { _status.value = it }
            }
        }

        override fun onServiceDisconnected(name: ComponentName?) {
            service = null
            bound = false
        }
    }

    fun bind() {
        if (bound) return
        val context = getApplication<Application>()
        context.bindService(
            Intent(context, RecordingService::class.java),
            connection,
            Context.BIND_AUTO_CREATE,
        )
    }

    fun unbind() {
        if (!bound) return
        runCatching { getApplication<Application>().unbindService(connection) }
        bound = false
        service = null
        statusJob?.cancel()
    }

    fun updateSettings(transform: (AppSettings) -> AppSettings) {
        val updated = transform(_settings.value)
        _settings.value = updated
        Prefs.save(getApplication(), updated)
    }

    fun updateEncoder(transform: (EncoderSettings) -> EncoderSettings) {
        updateSettings { it.copy(encoder = transform(it.encoder).validated()) }
    }

    fun setRelay(url: String, token: String, live: Boolean) {
        updateSettings { it.copy(relayUrl = url, relayToken = token, liveMode = live) }
    }

    /** Validates the relay fields and reports the first problem it finds. */
    fun validateRelay(): String? {
        val current = _settings.value
        if (!current.liveMode) return null
        if (current.relayUrl.isBlank()) return "enter the relay URL for live mode"
        val parsed = RelayEndpoint.parse(current.relayUrl, current.relayToken)
        if (parsed.isFailure) return parsed.exceptionOrNull()?.message
        return null
    }

    /**
     * Applies a scanned pairing code. Returns null on success, or a message the
     * scanner sheet shows without closing.
     */
    fun applyPairing(raw: String): String? {
        val payload = com.m5dev.resaitrea.core.Pairing.parse(raw).getOrElse { error ->
            return error.message ?: "unreadable pairing code"
        }
        updateSettings {
            it.copy(
                relayUrl = payload.endpoint.url,
                relayToken = payload.endpoint.token,
                liveMode = true,
            )
        }
        _message.value = "Paired with ${payload.label ?: payload.endpoint.displayHost}"
        return null
    }

    fun startRecording(resultCode: Int, data: Intent) {
        val context = getApplication<Application>()
        val intent = RecordingService.startIntent(context, resultCode, data, _settings.value)
        androidx.core.content.ContextCompat.startForegroundService(context, intent)
        bind()
    }

    fun stopRecording() = service?.stopCapture(userInitiated = true)
        ?: RecordingService.command(getApplication(), RecordingService.ACTION_STOP)

    fun togglePause() = service?.togglePause()
        ?: RecordingService.command(getApplication(), RecordingService.ACTION_TOGGLE_PAUSE)

    /** Runs the 3-2-1 countdown, then invokes [onFinished] unless cancelled. */
    fun startCountdown(seconds: Int, onFinished: () -> Unit) {
        countdownJob?.cancel()
        if (seconds <= 0) {
            onFinished()
            return
        }
        countdownJob = viewModelScope.launch {
            val state = CountdownState(seconds)
            _countdown.value = state.remaining
            while (true) {
                delay(1_000)
                val next = state.tick()
                _countdown.value = next
                if (next == null) break
            }
            _countdown.value = null
            if (!state.isFinished || state.remaining <= 0) {
                onFinished()
            }
        }
    }

    fun cancelCountdown() {
        countdownJob?.cancel()
        countdownJob = null
        _countdown.value = null
    }

    fun refreshRecordings() {
        _recordings.value = Recordings.query(getApplication())
    }

    fun deleteRecording(item: RecordingItem) {
        runCatching {
            getApplication<Application>().contentResolver.delete(item.uri, null, null)
        }
        refreshRecordings()
    }

    fun onRecordingFinished(result: RecordingResult) {
        _message.value = if (result.uri != null) {
            "Saved ${result.displayName} (${com.m5dev.resaitrea.core.StatsFormat.humanBytes(result.sizeBytes)})"
        } else {
            "Recording failed to save"
        }
        refreshRecordings()
    }

    fun consumeMessage() {
        _message.value = null
    }

    fun clearFinishedState() {
        if (_status.value.phase == com.m5dev.resaitrea.service.RecorderPhase.FINISHED) {
            _status.value = RecorderStatus()
        }
    }

    override fun onCleared() {
        unbind()
        super.onCleared()
    }

    companion object {
        fun uriFor(context: Context, item: RecordingItem): Uri = item.uri
    }
}
