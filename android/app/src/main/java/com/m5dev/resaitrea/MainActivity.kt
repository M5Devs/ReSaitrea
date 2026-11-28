// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.material3.SnackbarHostState
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.m5dev.resaitrea.crash.CrashHandler
import com.m5dev.resaitrea.core.CrashReport
import com.m5dev.resaitrea.trim.TrimActivity
import com.m5dev.resaitrea.ui.CrashReportSheet
import com.m5dev.resaitrea.ui.CountdownOverlay
import com.m5dev.resaitrea.ui.HomeScreen
import com.m5dev.resaitrea.ui.PairingSheet
import com.m5dev.resaitrea.ui.RecorderViewModel
import com.m5dev.resaitrea.ui.SettingsSheet
import com.m5dev.resaitrea.ui.theme.ReSaitreaTheme

/**
 * Hosts the Compose UI, asks for the screen-capture consent and forwards the
 * result to [com.m5dev.resaitrea.service.RecordingService].
 *
 * Everything a recording needs lives in the service, so leaving this activity
 * (or rotating it) never interrupts a take.
 */
class MainActivity : ComponentActivity() {

    private val viewModel: RecorderViewModel by viewModels()
    private lateinit var projectionManager: MediaProjectionManager

    private var pendingStart = false

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions(),
    ) { grants ->
        val micDenied = grants[Manifest.permission.RECORD_AUDIO] == false
        if (micDenied) {
            toast(getString(R.string.permission_mic_required))
        }
        if (pendingStart) {
            pendingStart = false
            requestProjection()
        }
    }

    private val projectionLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        val data = result.data
        if (result.resultCode != RESULT_OK || data == null) {
            toast("Screen capture permission denied")
            return@registerForActivityResult
        }
        viewModel.startRecording(result.resultCode, data)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        projectionManager = getSystemService(MediaProjectionManager::class.java)

        setContent {
            ReSaitreaTheme {
                ReSaitreaApp(viewModel = viewModel, onRequestStart = ::requestStart)
            }
        }
    }

    override fun onStart() {
        super.onStart()
        viewModel.bind()
        viewModel.refreshRecordings()
    }

    override fun onStop() {
        viewModel.unbind()
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        viewModel.refreshRecordings()
        if (intent?.action == ACTION_REQUEST_RECORD) {
            intent.action = null
            requestStart()
        }
    }

    /** Validates permissions, runs the countdown, then shows the consent dialog. */
    private fun requestStart() {
        val relayProblem = viewModel.validateRelay()
        if (relayProblem != null) {
            toast(relayProblem)
            return
        }
        val missing = requiredPermissions().filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isNotEmpty()) {
            pendingStart = true
            permissionLauncher.launch(missing.toTypedArray())
            return
        }
        val settings = viewModel.settings.value
        if (settings.floatingPill && !Settings.canDrawOverlays(this)) {
            toast(getString(R.string.permission_overlay_required))
        }
        viewModel.startCountdown(settings.countdownSeconds) { requestProjection() }
    }

    private fun requestProjection() {
        val intent = projectionManager.createScreenCaptureIntent()
        projectionLauncher.launch(intent)
    }

    private fun requiredPermissions(): List<String> = buildList {
        add(Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            add(Manifest.permission.POST_NOTIFICATIONS)
        }
        if (viewModel.settings.value.facecam) {
            add(Manifest.permission.CAMERA)
        }
    }

    private fun toast(message: String) {
        Toast.makeText(this, message, Toast.LENGTH_SHORT).show()
    }

    companion object {
        const val ACTION_REQUEST_RECORD = "com.m5dev.resaitrea.action.REQUEST_RECORD"
    }
}

@Composable
private fun ReSaitreaApp(viewModel: RecorderViewModel, onRequestStart: () -> Unit) {
    var showSettings by remember { mutableStateOf(false) }
    var showPairing by remember { mutableStateOf(false) }
    val countdown by viewModel.countdown.collectAsStateWithLifecycle()
    val snackbar = remember { SnackbarHostState() }
    val context = androidx.compose.ui.platform.LocalContext.current
    // Offered once per launch: the previous run's report, if it crashed.
    var pendingCrash by remember { mutableStateOf(CrashHandler.pending(context)) }

    androidx.compose.foundation.layout.Box {
        HomeScreen(
            viewModel = viewModel,
            onStart = onRequestStart,
            onOpenSettings = { showSettings = true },
            onPlay = { item -> playRecording(context, item.uri) },
            onTrim = { item ->
                context.startActivity(
                    Intent(context, TrimActivity::class.java)
                        .putExtra(TrimActivity.EXTRA_URI, item.uri.toString())
                        .putExtra(TrimActivity.EXTRA_NAME, item.name),
                )
            },
            snackbarHostState = snackbar,
        )
        CountdownOverlay(value = countdown, onCancel = viewModel::cancelCountdown)
    }

    if (showSettings) {
        SettingsSheet(
            viewModel = viewModel,
            onDismiss = { showSettings = false },
            onScanPairing = {
                showSettings = false
                showPairing = true
            },
        )
    }
    if (showPairing) {
        PairingSheet(
            onDismiss = { showPairing = false },
            onScanned = viewModel::applyPairing,
        )
    }
    pendingCrash?.let { report: CrashReport ->
        CrashReportSheet(
            report = report,
            onDismiss = {
                CrashHandler.dismiss(context, report.id)
                pendingCrash = null
            },
        )
    }

    val status by viewModel.status.collectAsStateWithLifecycle()
    LaunchedEffect(status.lastResult) {
        status.lastResult?.let { viewModel.onRecordingFinished(it) }
    }
}

private fun playRecording(context: android.content.Context, uri: Uri) {
    val intent = Intent(Intent.ACTION_VIEW).apply {
        setDataAndType(uri, "video/mp4")
        addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    }
    runCatching { context.startActivity(intent) }
        .onFailure { Toast.makeText(context, "No video player", Toast.LENGTH_SHORT).show() }
}
