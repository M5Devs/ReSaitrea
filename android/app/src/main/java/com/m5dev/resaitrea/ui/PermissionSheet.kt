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
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.m5dev.resaitrea.R
import com.m5dev.resaitrea.core.RecorderPermission

/**
 * The permission walkthrough shown before the first take.
 *
 * Each missing permission gets its own row with a button that does the right
 * thing for that permission: a runtime request for the microphone, the
 * notification permission and the camera, and the system overlay settings page
 * for "display over other apps" (there is no runtime dialog for that one).
 *
 * Overlay access is optional: recording works without it, only the floating
 * controls and the overlay countdown are unavailable, so the sheet offers to
 * continue instead of blocking.
 */
@OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)
@Composable
fun PermissionSheet(
    missing: List<RecorderPermission>,
    onGrant: (RecorderPermission) -> Unit,
    onContinue: () -> Unit,
    onDismiss: () -> Unit,
) {
    if (missing.isEmpty()) return
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheetState) {
        Column(Modifier.padding(start = 20.dp, end = 20.dp, bottom = 28.dp)) {
            Text(
                text = stringResource(R.string.setup_title),
                style = MaterialTheme.typography.headlineSmall,
            )
            Spacer(Modifier.height(8.dp))
            Text(
                text = stringResource(R.string.setup_body),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Spacer(Modifier.height(16.dp))
            missing.forEach { requirement ->
                PermissionRow(requirement = requirement, onGrant = { onGrant(requirement) })
                Spacer(Modifier.height(10.dp))
            }
            Spacer(Modifier.height(6.dp))
            val blocking = missing.any { it.blocking }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.End,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                TextButton(onClick = onDismiss) {
                    Text(stringResource(R.string.setup_close))
                }
                if (!blocking) {
                    Button(onClick = onContinue) {
                        Text(stringResource(R.string.setup_record_anyway))
                    }
                }
            }
        }
    }
}

@Composable
private fun PermissionRow(requirement: RecorderPermission, onGrant: () -> Unit) {
    val (title, body) = when (requirement) {
        RecorderPermission.MIC ->
            R.string.setup_mic_title to R.string.setup_mic_body
        RecorderPermission.NOTIFICATIONS ->
            R.string.setup_notifications_title to R.string.setup_notifications_body
        RecorderPermission.OVERLAY ->
            R.string.setup_overlay_title to R.string.setup_overlay_body
        RecorderPermission.CAMERA ->
            R.string.setup_camera_title to R.string.setup_camera_body
    }
    Card(
        shape = RoundedCornerShape(18.dp),
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.55f),
        ),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(stringResource(title), style = MaterialTheme.typography.titleMedium)
                    Spacer(Modifier.width(8.dp))
                    AssistChip(
                        onClick = onGrant,
                        label = {
                            Text(
                                stringResource(
                                    if (requirement.blocking) R.string.setup_required
                                    else R.string.setup_optional,
                                ),
                                style = MaterialTheme.typography.labelSmall,
                            )
                        },
                    )
                }
                Spacer(Modifier.height(4.dp))
                Text(
                    stringResource(body),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            Button(onClick = onGrant, shape = RoundedCornerShape(14.dp)) {
                Text(
                    stringResource(
                        if (requirement == RecorderPermission.OVERLAY) {
                            R.string.setup_open_settings
                        } else {
                            R.string.setup_grant
                        },
                    ),
                )
            }
        }
    }
}
