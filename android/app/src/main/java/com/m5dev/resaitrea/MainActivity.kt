// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea

import android.Manifest
import android.content.Intent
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
import androidx.compose.material3.SnackbarHostState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.m5dev.resaitrea.core.RecorderPermission
import com.m5dev.resaitrea.crash.CrashHandler
import com.m5dev.resaitrea.core.CrashReport
import com.m5dev.resaitrea.trim.TrimActivity
import com.m5dev.resaitrea.ui.CountdownOverlay
import com.m5dev.resaitrea.ui.CrashReportSheet
import com.m5dev.resaitrea.ui.HomeScreen
import com.m5dev.resaitrea.ui.PairingSheet
import com.m5dev.resaitrea.ui.PermissionSheet
import com.m5dev.resaitrea.ui.RecorderViewModel
import com.m5dev.resaitrea.ui.RepairSheet
import com.m5dev.resaitrea.ui.SettingsSheet
import com.m5dev.resaitrea.ui.theme.ReSaitreaTheme

/**
 * Hosts the Compose UI, walks the user through the permissions a take needs and
 * asks for screen-capture consent.
 *
 * Everything a recording needs lives in the service, so leaving this activity
 * (or rotating it) never interrupts a take. The 3-2-1 countdown also runs in the
 * service: it must finish before capture starts, and it has to be visible on
 * whatever screen the user switched to.
 */
class MainActivity : ComponentActivity() {

    private val viewModel: RecorderViewModel by viewModels()
    private lateinit var projectionManager: MediaProjectionManager

    private var pendingStart = false

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions(),
    ) {
        viewModel.refreshPermissions()
        continueStartIfReady()
    }

    private val projectionLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        val data = result.data
        if (result.resultCode != RESULT_OK || data == null) {
            toast(getString(R.string.capture_denied))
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
        viewModel.refreshPermissions()
    }

    override fun onStop() {
        viewModel.unbind()
        super.onStop()
    }

    override fun onResume() {
        super.onResume()
        viewModel.refreshRecordings()
        // Coming back from the overlay settings page changes the answer.
        viewModel.refreshPermissions()
        if (intent?.action == ACTION_REQUEST_RECORD) {
            intent.action = null
            pendingStart = true
            requestStart()
        }
        continueStartIfReady()
    }

    /**
     * Checks every requirement the configured features need, shows the
     * onboarding sheet for what is missing, and only then asks Android for
     * screen capture.
     */
    private fun requestStart() {
        val relayProblem = viewModel.validateRelay()
        if (relayProblem != null) {
            toast(relayProblem)
            return
        }
        pendingStart = true
        viewModel.refreshPermissions()
        // Optional requirements (overlay access) do not block a take.
        if (viewModel.hasBlockingPermissionProblem) return
        requestProjection()
    }

    /** Proceeds once nothing blocking is missing and a start is pending. */
    private fun continueStartIfReady() {
        if (!pendingStart) return
        if (viewModel.hasBlockingPermissionProblem) return
        pendingStart = false
        requestProjection()
    }

    private fun requestProjection() {
        projectionLauncher.launch(projectionManager.createScreenCaptureIntent())
    }

    /**
     * Runs the platform request that matches the requirement: runtime
     * permissions ask the system, overlay access opens its settings page (there
     * is no dialog for it).
     */
    internal fun grant(requirement: RecorderPermission) {
        when (requirement) {
            RecorderPermission.MIC -> permissionLauncher.launch(arrayOf(Manifest.permission.RECORD_AUDIO))
            RecorderPermission.NOTIFICATIONS -> {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    permissionLauncher.launch(arrayOf(Manifest.permission.POST_NOTIFICATIONS))
                }
            }
            RecorderPermission.CAMERA -> permissionLauncher.launch(arrayOf(Manifest.permission.CAMERA))
            RecorderPermission.OVERLAY -> openOverlaySettings()
        }
    }

    private fun openOverlaySettings() {
        val intent = Intent(
            Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
            Uri.parse("package:$packageName"),
        )
        runCatching { startActivity(intent) }.onFailure {
            toast(getString(R.string.permission_overlay_required))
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
    var showRepair by remember { mutableStateOf(false) }
    val snackbar = remember { SnackbarHostState() }
    val context = androidx.compose.ui.platform.LocalContext.current
    // Offered once per launch: the previous run's report, if it crashed.
    var pendingCrash by remember { mutableStateOf(CrashHandler.pending(context)) }

    val status by viewModel.status.collectAsStateWithLifecycle()
    val missing by viewModel.missingPermissions.collectAsStateWithLifecycle()
    val repair by viewModel.repair.collectAsStateWithLifecycle()
    var dismissedSetup by remember { mutableStateOf(false) }

    androidx.compose.foundation.layout.Box {
        HomeScreen(
            viewModel = viewModel,
            onStart = onRequestStart,
            onOpenSettings = { showSettings = true },
            onOpenSetup = {
                dismissedSetup = false
                viewModel.refreshPermissions()
            },
            onRepair = {
                showRepair = true
                viewModel.scanForRepair()
            },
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
        // The service owns the countdown; this mirrors its numbers in-app so the
        // user sees them even without overlay permission.
        CountdownOverlay(value = status.countdown, onCancel = viewModel::cancelCountdown)
    }

    if (missing.isNotEmpty() && !dismissedSetup) {
        PermissionSheet(
            missing = missing,
            onGrant = { requirement -> grantFrom(context, requirement) },
            onContinue = {
                dismissedSetup = true
                onRequestStart()
            },
            onDismiss = { dismissedSetup = true },
        )
    }

    LaunchedEffect(repair.lastMessage) {
        repair.lastMessage?.let { message ->
            snackbar.showSnackbar(message)
            viewModel.consumeRepairMessage()
        }
    }

    if (showRepair) {
        RepairSheet(
            state = repair,
            onScan = viewModel::scanForRepair,
            onRepairOne = viewModel::repair,
            onRepairAll = viewModel::repairAll,
            onDismiss = { showRepair = false },
        )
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

    LaunchedEffect(status.lastResult) {
        status.lastResult?.let { viewModel.onRecordingFinished(it) }
    }
}

/**
 * Starts the platform request for one requirement from a composable.
 *
 * The activity owns the launchers, so this goes through the context cast - the
 * sheet is only ever hosted by [MainActivity].
 */
private fun grantFrom(context: android.content.Context, requirement: RecorderPermission) {
    (context as? MainActivity)?.grant(requirement)
}

private fun playRecording(context: android.content.Context, uri: Uri) {
    val intent = Intent(Intent.ACTION_VIEW).apply {
        setDataAndType(uri, "video/mp4")
        addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
    }
    runCatching { context.startActivity(intent) }
        .onFailure { Toast.makeText(context, "No video player", Toast.LENGTH_SHORT).show() }
}
