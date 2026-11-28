// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.AssistChip
import androidx.compose.material3.AssistChipDefaults
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.FilledIconButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.scale
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.m5dev.resaitrea.core.StatsFormat
import com.m5dev.resaitrea.live.RelayStats
import com.m5dev.resaitrea.service.RecorderPhase
import com.m5dev.resaitrea.service.RecorderStatus

/**
 * The recorder home screen: one primary action, the live counters, and the
 * recordings the app produced.
 */
@OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)
@Composable
fun HomeScreen(
    viewModel: RecorderViewModel,
    onStart: () -> Unit,
    onOpenSettings: () -> Unit,
    onOpenSetup: () -> Unit,
    onRepair: () -> Unit,
    onPlay: (RecordingItem) -> Unit,
    onTrim: (RecordingItem) -> Unit,
    snackbarHostState: SnackbarHostState,
) {
    val status by viewModel.status.collectAsStateWithLifecycle()
    val settings by viewModel.settings.collectAsStateWithLifecycle()
    val recordings by viewModel.recordings.collectAsStateWithLifecycle()
    val message by viewModel.message.collectAsStateWithLifecycle()
    val missingPermissions by viewModel.missingPermissions.collectAsStateWithLifecycle()

    androidx.compose.runtime.LaunchedEffect(message) {
        if (message != null) {
            snackbarHostState.showSnackbar(message!!)
            viewModel.consumeMessage()
        }
    }

    Scaffold(
        snackbarHost = { SnackbarHost(snackbarHostState) },
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text(
                            text = "ReSaitrea",
                            style = MaterialTheme.typography.headlineMedium,
                            fontWeight = FontWeight.SemiBold,
                        )
                        Text(
                            text = "Encode once, distribute smartly",
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                },
                actions = {
                    IconButton(onClick = onOpenSettings) {
                        Icon(Icons.Filled.Settings, contentDescription = "Settings")
                    }
                },
                colors = TopAppBarDefaults.topAppBarColors(
                    containerColor = MaterialTheme.colorScheme.background,
                ),
            )
        },
        containerColor = MaterialTheme.colorScheme.background,
    ) { padding ->
        LazyColumn(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
            contentPadding = PaddingValues(start = 16.dp, end = 16.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            if (status.warning != null) {
                item { WarningCard(warning = status.warning!!) }
            }
            if (missingPermissions.isNotEmpty()) {
                item {
                    SetupCard(
                        missing = missingPermissions.size,
                        blocking = missingPermissions.any { it.blocking },
                        onOpenSetup = onOpenSetup,
                    )
                }
            }
            item {
                RecordCard(
                    status = status,
                    resolutionLabel = settings.encoder.resolutionLabel,
                    onPrimary = {
                        if (status.isActive) {
                            viewModel.stopRecording()
                        } else {
                            viewModel.clearFinishedState()
                            onStart()
                        }
                    },
                    onSecondary = { viewModel.togglePause() },
                )
            }
            item {
                LiveBar(
                    settings = settings,
                    status = status,
                    onOpenSettings = onOpenSettings,
                )
            }
            item {
                RecordingsHeader(
                    count = recordings.size,
                    onRefresh = viewModel::refreshRecordings,
                    onRepair = onRepair,
                )
            }
            if (recordings.isEmpty()) {
                item {
                    EmptyRecordings()
                }
            } else {
                items(recordings, key = { it.uri.toString() }) { item ->
                    RecordingRow(
                        item = item,
                        onPlay = { onPlay(item) },
                        onTrim = { onTrim(item) },
                        onDelete = { viewModel.deleteRecording(item) },
                    )
                }
            }
        }
    }
}

@Composable
private fun RecordCard(
    status: RecorderStatus,
    resolutionLabel: String,
    onPrimary: () -> Unit,
    onSecondary: () -> Unit,
) {
    val phase = status.phase
    val active = status.isActive
    val accent = when (phase) {
        RecorderPhase.PAUSED -> MaterialTheme.colorScheme.secondary
        RecorderPhase.RECORDING -> Color(0xFFFF6B6B)
        RecorderPhase.ERROR -> MaterialTheme.colorScheme.error
        else -> MaterialTheme.colorScheme.primary
    }

    Card(
        shape = RoundedCornerShape(28.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(
            modifier = Modifier
                .background(
                    Brush.verticalGradient(
                        0f to MaterialTheme.colorScheme.surface,
                        1f to MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.55f),
                    ),
                )
                .padding(20.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = when (phase) {
                        RecorderPhase.RECORDING -> "Recording"
                        RecorderPhase.PAUSED -> "Paused"
                        RecorderPhase.COUNTDOWN -> "Starting"
                        RecorderPhase.FINISHED -> "Saved"
                        RecorderPhase.ERROR -> "Error"
                        RecorderPhase.IDLE -> "Ready"
                    },
                    style = MaterialTheme.typography.titleMedium,
                    color = accent,
                    fontWeight = FontWeight.SemiBold,
                )
                Text(
                    text = if (active) StatsFormat.mmss(status.elapsedMs) else resolutionLabel,
                    style = MaterialTheme.typography.titleMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }

            Spacer(Modifier.height(18.dp))

            if (active) {
                PulsingDot(color = accent, paused = phase == RecorderPhase.PAUSED)
                Spacer(Modifier.height(10.dp))
                Text(
                    text = "${StatsFormat.humanBytes(status.bytes)} · ${statsFrames(status.frames)}",
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(16.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Button(onClick = onSecondary, shape = RoundedCornerShape(16.dp)) {
                        Text(if (phase == RecorderPhase.PAUSED) "Resume" else "Pause")
                    }
                    Button(
                        onClick = onPrimary,
                        shape = RoundedCornerShape(16.dp),
                        colors = androidx.compose.material3.ButtonDefaults.buttonColors(
                            containerColor = Color(0xFFFF6B6B),
                            contentColor = Color(0xFF1A0A0A),
                        ),
                    ) {
                        Text("Stop")
                    }
                }
            } else {
                Box(
                    modifier = Modifier
                        .size(128.dp)
                        .border(3.dp, accent.copy(alpha = 0.35f), CircleShape)
                        .padding(10.dp),
                ) {
                    FilledIconButton(
                        onClick = onPrimary,
                        shape = CircleShape,
                        modifier = Modifier.fillMaxSize(),
                    ) {
                        Box(
                            Modifier
                                .size(34.dp)
                                .background(accent, CircleShape),
                        )
                    }
                }
                Spacer(Modifier.height(14.dp))
                Text(
                    text = when (phase) {
                        RecorderPhase.ERROR -> status.error ?: "Recording failed"
                        RecorderPhase.FINISHED ->
                            "Saved ${status.lastResult?.displayName ?: "recording"}"
                        else -> "Tap to start · ${status.outputName ?: "screen + audio"}"
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    color = if (phase == RecorderPhase.ERROR) {
                        MaterialTheme.colorScheme.error
                    } else {
                        MaterialTheme.colorScheme.onSurfaceVariant
                    },
                )
            }
        }
    }
}

private fun statsFrames(frames: Long): String =
    if (frames <= 0) "starting…" else "$frames frames"

@Composable
private fun PulsingDot(color: Color, paused: Boolean) {
    val transition = rememberInfiniteTransition(label = "pulse")
    val scale by transition.animateFloat(
        initialValue = if (paused) 1f else 0.85f,
        targetValue = if (paused) 1f else 1.15f,
        animationSpec = infiniteRepeatable(tween(900)),
        label = "pulseScale",
    )
    val animated by animateFloatAsState(if (paused) 1f else scale, label = "dot")
    Box(
        Modifier
            .size(14.dp)
            .scale(animated)
            .background(color, CircleShape),
    )
}

@Composable
private fun LiveBar(
    settings: com.m5dev.resaitrea.settings.AppSettings,
    status: RecorderStatus,
    onOpenSettings: () -> Unit,
) {
    val enabled = settings.liveMode
    Card(
        shape = RoundedCornerShape(20.dp),
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.6f),
        ),
        modifier = Modifier
            .fillMaxWidth()
            .clickable(onClick = onOpenSettings),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Box(
                Modifier
                    .size(10.dp)
                    .background(
                        when {
                            !enabled -> MaterialTheme.colorScheme.onSurfaceVariant
                            status.relay.connected -> MaterialTheme.colorScheme.primary
                            status.isActive -> Color(0xFFFFC857)
                            else -> MaterialTheme.colorScheme.onSurfaceVariant
                        },
                        CircleShape,
                    ),
            )
            Column(Modifier.weight(1f)) {
                Text(
                    text = if (enabled) "Live mode" else "Local recording only",
                    style = MaterialTheme.typography.titleMedium,
                )
                Text(
                    text = when {
                        status.relayError != null -> status.relayError!!
                        !enabled -> "Add a relay to stream while recording"
                        status.relay == RelayStats.Empty -> settings.relayUrl.ifBlank { "No relay set" }
                        else -> StatsFormat.liveSummary(
                            status.relay.sent,
                            status.relay.dropped,
                            status.relay.queueDepth,
                        )
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            if (status.internalAudio) {
                AssistChip(
                    onClick = onOpenSettings,
                    label = { Text("dual audio") },
                    colors = AssistChipDefaults.assistChipColors(
                        labelColor = MaterialTheme.colorScheme.primary,
                    ),
                )
            }
        }
    }
}

@Composable
private fun RecordingsHeader(count: Int, onRefresh: () -> Unit, onRepair: () -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(top = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(
            text = if (count == 0) "Recordings" else "Recordings · $count",
            style = MaterialTheme.typography.titleMedium,
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(
                selected = false,
                onClick = onRepair,
                label = { Text("Repair") },
            )
            FilterChip(
                selected = false,
                onClick = onRefresh,
                label = { Text("Refresh") },
            )
        }
    }
}

@Composable
private fun EmptyRecordings() {
    Surface(
        shape = RoundedCornerShape(20.dp),
        color = MaterialTheme.colorScheme.surface,
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(Modifier.padding(20.dp)) {
            Text("Nothing recorded yet", style = MaterialTheme.typography.titleMedium)
            Spacer(Modifier.height(6.dp))
            Text(
                "Takes are saved to DCIM/ReSaitrea with the pause gaps removed.",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun RecordingRow(
    item: RecordingItem,
    onPlay: () -> Unit,
    onTrim: () -> Unit,
    onDelete: () -> Unit,
) {
    Card(
        shape = RoundedCornerShape(18.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Column(Modifier.weight(1f)) {
                Text(item.name, style = MaterialTheme.typography.titleMedium, maxLines = 1)
                Text(
                    text = buildString {
                        if (item.durationMs > 0) {
                            append(StatsFormat.mmss(item.durationMs))
                            append(" · ")
                        }
                        append(StatsFormat.humanBytes(item.sizeBytes))
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            IconButton(onClick = onTrim) {
                Text("trim", style = MaterialTheme.typography.labelLarge)
            }
            IconButton(onClick = onPlay) {
                Icon(Icons.Filled.PlayArrow, contentDescription = "Play")
            }
            IconButton(onClick = onDelete) {
                Icon(Icons.Filled.Delete, contentDescription = "Delete")
            }
        }
    }
}

/** A problem the service reported (missing overlay access, hidden notification…). */
@Composable
private fun WarningCard(warning: String) {
    Card(
        shape = RoundedCornerShape(18.dp),
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.errorContainer.copy(alpha = 0.7f),
        ),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Column(Modifier.padding(14.dp)) {
            Text(
                text = "Setup needed",
                style = MaterialTheme.typography.titleSmall,
                color = MaterialTheme.colorScheme.onErrorContainer,
            )
            Spacer(Modifier.height(4.dp))
            Text(
                text = warning,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onErrorContainer,
            )
        }
    }
}

/** Entry point for the permission walkthrough, shown while something is missing. */
@Composable
private fun SetupCard(missing: Int, blocking: Boolean, onOpenSetup: () -> Unit) {
    Card(
        shape = RoundedCornerShape(18.dp),
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.6f),
        ),
        modifier = Modifier
            .fillMaxWidth()
            .clickable(onClick = onOpenSetup),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Column(Modifier.weight(1f)) {
                Text(
                    text = if (blocking) "Finish setup to record" else "Optional setup",
                    style = MaterialTheme.typography.titleMedium,
                )
                Text(
                    text = if (missing == 1) {
                        "1 permission still needed"
                    } else {
                        "$missing permissions still needed"
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            AssistChip(
                onClick = onOpenSetup,
                label = { Text("Review") },
            )
        }
    }
}
