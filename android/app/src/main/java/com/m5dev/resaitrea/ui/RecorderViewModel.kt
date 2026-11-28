// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.Manifest
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.provider.Settings
import android.net.Uri
import android.os.IBinder
import androidx.core.content.ContextCompat
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.m5dev.resaitrea.capture.RecordingResult
import com.m5dev.resaitrea.core.CountdownState
import com.m5dev.resaitrea.capture.Mp4Repairer
import com.m5dev.resaitrea.capture.RepairCandidate
import com.m5dev.resaitrea.capture.RepairCandidates
import com.m5dev.resaitrea.capture.RepairOutcome
import com.m5dev.resaitrea.core.EncoderSettings
import com.m5dev.resaitrea.core.OverlayRequest
import com.m5dev.resaitrea.core.PermissionSnapshot
import com.m5dev.resaitrea.core.RecorderPermission
import com.m5dev.resaitrea.core.RecorderRequirements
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

    private val _repair = MutableStateFlow(RepairState())
    val repair: StateFlow<RepairState> = _repair.asStateFlow()

    private val _permissions = MutableStateFlow<List<RecorderPermission>>(emptyList())

    /** Requirements currently missing, in the order the sheet presents them. */
    val missingPermissions: StateFlow<List<RecorderPermission>> = _permissions.asStateFlow()

    /** Requirements that must be granted before capture may start. */
    val hasBlockingPermissionProblem: Boolean get() = _permissions.value.any { it.blocking }

    private val _recordings = MutableStateFlow<List<RecordingItem>>(emptyList())
    val recordings: StateFlow<List<RecordingItem>> = _recordings.asStateFlow()

    private val _message = MutableStateFlow<String?>(null)
    val message: StateFlow<String?> = _message.asStateFlow()

    private var service: RecordingService? = null
    private var bound = false
    private var statusJob: Job? = null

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
        refreshPermissions()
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

    /**
     * Cancels the pre-roll countdown. The service owns the countdown, so this
     * is a command rather than local state.
     */
    fun cancelCountdown() {
        RecordingService.command(getApplication(), RecordingService.ACTION_CANCEL)
    }

    /** Re-reads the permission state, including `Settings.canDrawOverlays`. */
    fun refreshPermissions() {
        val context = getApplication<Application>()
        val settings = _settings.value
        val snapshot = PermissionSnapshot(
            sdkInt = android.os.Build.VERSION.SDK_INT,
            micGranted = granted(context, Manifest.permission.RECORD_AUDIO),
            notificationsGranted = android.os.Build.VERSION.SDK_INT < 33 ||
                granted(context, Manifest.permission.POST_NOTIFICATIONS),
            overlayGranted = Settings.canDrawOverlays(context),
            cameraGranted = granted(context, Manifest.permission.CAMERA),
        )
        _permissions.value = RecorderRequirements.missing(
            snapshot = snapshot,
            overlays = OverlayRequest(
                floatingPill = settings.floatingPill,
                brush = settings.brush,
                facecam = settings.facecam,
                countdownSeconds = settings.countdownSeconds,
            ),
            cameraRequested = settings.facecam,
        )
    }

    private fun granted(context: Application, permission: String): Boolean =
        ContextCompat.checkSelfPermission(context, permission) == PackageManager.PERMISSION_GRANTED

    // ------------------------------------------------------------------ repair

    fun scanForRepair() {
        _repair.value = _repair.value.copy(scanning = true)
        viewModelScope.launch {
            val candidates = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                RepairCandidates.scan(getApplication())
            }
            _repair.value = RepairState(candidates = candidates)
        }
    }

    fun repairAll() {
        val candidates = _repair.value.candidates
        if (candidates.isEmpty() || _repair.value.busy) return
        viewModelScope.launch {
            _repair.value = _repair.value.copy(busy = true)
            val results = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                candidates.map { candidate -> candidate to repairNow(candidate) }
            }
            finishRepair(results)
        }
    }

    fun repair(candidate: RepairCandidate) {
        if (_repair.value.busy) return
        viewModelScope.launch {
            _repair.value = _repair.value.copy(busy = true)
            val result = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                repairNow(candidate)
            }
            finishRepair(listOf(candidate to result))
        }
    }

    private fun repairNow(candidate: RepairCandidate): RepairOutcome {
        val context = getApplication<Application>()
        val fps = _settings.value.encoder.fps
        return when {
            candidate.file != null ->
                Mp4Repairer.repairFile(context, candidate.file, candidate.name, fps)
            candidate.uri != null ->
                Mp4Repairer.repair(context, candidate.uri, fps)
            else -> RepairOutcome(false, error = "nothing to read")
        }
    }

    private fun finishRepair(results: List<Pair<RepairCandidate, RepairOutcome>>) {
        val repaired = results.filter { it.second.ok }
        val failed = results.filterNot { it.second.ok }
        _repair.value = _repair.value.copy(
            busy = false,
            candidates = _repair.value.candidates - repaired.map { it.first }.toSet(),
            lastMessage = when {
                repaired.isNotEmpty() -> {
                    val outcome = repaired.first().second
                    "Repaired ${outcome.displayName ?: repaired.first().first.name}" +
                        " (${outcome.frames} frames)"
                }
                failed.isNotEmpty() ->
                    "Could not repair ${failed.first().first.name}: " +
                        (failed.first().second.error ?: "unknown error")
                else -> "Nothing to repair"
            },
        )
        refreshRecordings()
    }

    fun consumeRepairMessage() {
        _repair.value = _repair.value.copy(lastMessage = null)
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
        _message.value = when {
            result.uri != null ->
                "Saved ${result.displayName} " +
                    "(${com.m5dev.resaitrea.core.StatsFormat.humanBytes(result.sizeBytes)})"
            result.frames > 0 ->
                "The take could not be finished (${result.error ?: "unknown error"}); " +
                    "use Repair in Recordings to rebuild it"
            else -> "Recording failed: ${result.error ?: "nothing was written"}"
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

/** Progress and results of the repair tool. */
data class RepairState(
    val scanning: Boolean = false,
    val busy: Boolean = false,
    val candidates: List<RepairCandidate> = emptyList(),
    val lastMessage: String? = null,
)
