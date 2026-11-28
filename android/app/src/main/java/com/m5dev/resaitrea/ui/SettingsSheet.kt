// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.m5dev.resaitrea.core.EncoderSettings
import com.m5dev.resaitrea.core.RelayEndpoint
import com.m5dev.resaitrea.live.HubNative
import kotlin.math.roundToInt

/** Encoder, overlay and relay configuration. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SettingsSheet(
    viewModel: RecorderViewModel,
    onDismiss: () -> Unit,
    onScanPairing: () -> Unit,
) {
    val settings by viewModel.settings.collectAsStateWithLifecycle()
    val encoder = settings.encoder
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheetState) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .verticalScroll(rememberScrollState())
                .padding(start = 20.dp, end = 20.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Text("Capture", style = MaterialTheme.typography.titleMedium)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                EncoderSettings.presets().forEach { preset ->
                    FilterChip(
                        selected = encoder.height == preset.height && encoder.fps == preset.fps,
                        onClick = {
                            viewModel.updateEncoder {
                                preset.copy(
                                    audioEnabled = encoder.audioEnabled,
                                    captureInternalAudio = encoder.captureInternalAudio,
                                    micGainPercent = encoder.micGainPercent,
                                    internalGainPercent = encoder.internalGainPercent,
                                )
                            }
                        },
                        label = { Text("${preset.resolutionLabel}") },
                    )
                }
            }

            SliderRow(
                title = "Bitrate",
                value = "${encoder.bitrateKbps / 1000} Mbit/s",
                slider = encoder.bitrateKbps.toFloat(),
                range = 2_000f..40_000f,
                steps = 18,
                onChange = { value -> viewModel.updateEncoder { it.copy(bitrateKbps = value.roundToInt()) } },
            )
            SliderRow(
                title = "Keyframe interval",
                value = "${encoder.keyframeIntervalSec} s",
                slider = encoder.keyframeIntervalSec.toFloat(),
                range = 1f..10f,
                steps = 8,
                onChange = { value ->
                    viewModel.updateEncoder { it.copy(keyframeIntervalSec = value.roundToInt()) }
                },
            )

            HorizontalDivider()
            Text("Audio", style = MaterialTheme.typography.titleMedium)
            SwitchRow(
                title = "Microphone",
                subtitle = "Record narration with the built-in mic",
                checked = encoder.audioEnabled,
                onChange = { checked -> viewModel.updateEncoder { it.copy(audioEnabled = checked) } },
            )
            SwitchRow(
                title = "Internal audio",
                subtitle = "Capture what the phone plays (Android 10+)",
                checked = settings.internalAudio,
                onChange = { checked ->
                    viewModel.updateSettings { it.copy(internalAudio = checked) }
                    viewModel.updateEncoder { it.copy(captureInternalAudio = checked) }
                },
            )
            SliderRow(
                title = "Mic gain",
                value = "${encoder.micGainPercent}%",
                slider = encoder.micGainPercent.toFloat(),
                range = 0f..200f,
                steps = 19,
                onChange = { value -> viewModel.updateEncoder { it.copy(micGainPercent = value.roundToInt()) } },
            )
            SliderRow(
                title = "Internal gain",
                value = "${encoder.internalGainPercent}%",
                slider = encoder.internalGainPercent.toFloat(),
                range = 0f..200f,
                steps = 19,
                onChange = { value ->
                    viewModel.updateEncoder { it.copy(internalGainPercent = value.roundToInt()) }
                },
            )

            HorizontalDivider()
            Text("Live mode", style = MaterialTheme.typography.titleMedium)
            SwitchRow(
                title = "Stream while recording",
                subtitle = "One tunnel to the relay, which fans out to the rest",
                checked = settings.liveMode,
                onChange = { checked ->
                    viewModel.setRelay(settings.relayUrl, settings.relayToken, checked)
                },
            )
            OutlinedTextField(
                value = settings.relayUrl,
                onValueChange = { value ->
                    viewModel.setRelay(value, settings.relayToken, settings.liveMode)
                },
                label = { Text("Relay URL") },
                placeholder = { Text("wss://relay.example.com/stream") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth(),
                supportingText = {
                    val normalized = RelayEndpoint.normalize(settings.relayUrl)
                    Text(
                        when {
                            settings.relayUrl.isBlank() -> "ws://host:port or wss://host"
                            normalized == null -> "This URL is not valid"
                            normalized.startsWith("wss://") && !HubNative.supportsTls ->
                                "This build has no TLS support; use ws:// instead"
                            else -> "Connects to $normalized"
                        },
                    )
                },
                isError = settings.relayUrl.isNotBlank() &&
                    RelayEndpoint.normalize(settings.relayUrl) == null,
            )
            androidx.compose.material3.OutlinedButton(
                onClick = onScanPairing,
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("Scan pairing QR code")
            }
            OutlinedTextField(
                value = settings.relayToken,
                onValueChange = { value ->
                    viewModel.setRelay(settings.relayUrl, value, settings.liveMode)
                },
                label = { Text("Token (optional)") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth(),
            )

            HorizontalDivider()
            Text("On screen", style = MaterialTheme.typography.titleMedium)
            SwitchRow(
                title = "Floating controls",
                subtitle = "Pill with pause, stop, brush and facecam",
                checked = settings.floatingPill,
                onChange = { checked -> viewModel.updateSettings { it.copy(floatingPill = checked) } },
            )
            SwitchRow(
                title = "Screen brush at start",
                subtitle = "Draw over the screen while recording",
                checked = settings.brush,
                onChange = { checked -> viewModel.updateSettings { it.copy(brush = checked) } },
            )
            SwitchRow(
                title = "Facecam at start",
                subtitle = "Front camera bubble, recorded in place",
                checked = settings.facecam,
                onChange = { checked -> viewModel.updateSettings { it.copy(facecam = checked) } },
            )
            SliderRow(
                title = "Facecam size",
                value = "${settings.facecamPercent.roundToInt()}%",
                slider = settings.facecamPercent,
                range = 12f..40f,
                steps = 13,
                onChange = { value ->
                    viewModel.updateSettings { it.copy(facecamPercent = value) }
                },
            )
            SliderRow(
                title = "Countdown",
                value = if (settings.countdownSeconds == 0) "off" else "${settings.countdownSeconds}s",
                slider = settings.countdownSeconds.toFloat(),
                range = 0f..5f,
                steps = 4,
                onChange = { value ->
                    viewModel.updateSettings { it.copy(countdownSeconds = value.roundToInt()) }
                },
            )
            Spacer(Modifier.height(8.dp))
            Text(
                text = "Native core ${com.m5dev.resaitrea.live.HubNative.version()} · " +
                    "encoder ${encoder.width}×${encoder.height}@${encoder.fps}",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun SliderRow(
    title: String,
    value: String,
    slider: Float,
    range: ClosedFloatingPointRange<Float>,
    steps: Int,
    onChange: (Float) -> Unit,
) {
    Column {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(title, style = MaterialTheme.typography.bodyMedium)
            Text(value, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.primary)
        }
        Slider(
            value = slider.coerceIn(range.start, range.endInclusive),
            onValueChange = onChange,
            valueRange = range,
            steps = steps,
        )
    }
}

@Composable
private fun SwitchRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyMedium)
            Text(
                subtitle,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        Spacer(Modifier.width(8.dp))
        Switch(checked = checked, onCheckedChange = onChange)
    }
}
