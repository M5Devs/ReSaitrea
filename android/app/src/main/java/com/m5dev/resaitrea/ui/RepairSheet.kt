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
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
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
import com.m5dev.resaitrea.capture.RepairCandidate

/**
 * The repair tool: finds takes the muxer never finalised and rebuilds them.
 *
 * A take interrupted by a crash has no `moov` atom, so no player - not even the
 * gallery - can open it. The tool recovers the frames from the `mdat` and writes
 * a fresh, playable file next to the original.
 */
@OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)
@Composable
fun RepairSheet(
    state: RepairState,
    onScan: () -> Unit,
    onRepairOne: (RepairCandidate) -> Unit,
    onRepairAll: () -> Unit,
    onDismiss: () -> Unit,
) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheetState) {
        Column(Modifier.padding(start = 20.dp, end = 20.dp, bottom = 28.dp)) {
            Text(
                text = stringResource(R.string.repair_title),
                style = MaterialTheme.typography.headlineSmall,
            )
            Spacer(Modifier.height(8.dp))
            Text(
                text = stringResource(R.string.repair_body),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Spacer(Modifier.height(16.dp))
            if (state.busy) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.height(20.dp))
                    Text(
                        text = "  " + stringResource(R.string.repair_running),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                }
                Spacer(Modifier.height(12.dp))
            }
            when {
                state.scanning -> Text(stringResource(R.string.repair_scan) + "…")
                state.candidates.isEmpty() -> Text(
                    text = stringResource(R.string.repair_none),
                    style = MaterialTheme.typography.bodyMedium,
                )
                else -> LazyColumn(Modifier.height(220.dp)) {
                    items(state.candidates, key = { it.uri?.toString() ?: it.file?.path ?: it.name }) {
                        candidate ->
                        CandidateRow(candidate = candidate, onRepair = { onRepairOne(candidate) })
                        Spacer(Modifier.height(8.dp))
                    }
                }
            }
            Spacer(Modifier.height(10.dp))
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.End,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                TextButton(onClick = onScan) { Text(stringResource(R.string.repair_scan)) }
                Button(
                    onClick = onRepairAll,
                    enabled = state.candidates.isNotEmpty() && !state.busy,
                ) {
                    Text(stringResource(R.string.action_repair))
                }
            }
        }
    }
}

@Composable
private fun CandidateRow(candidate: RepairCandidate, onRepair: () -> Unit) {
    Card(
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(
            containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.55f),
        ),
        modifier = Modifier.fillMaxWidth(),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Column(Modifier.weight(1f)) {
                Text(candidate.name, style = MaterialTheme.typography.titleSmall)
                Text(
                    text = candidate.reason,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            TextButton(onClick = onRepair) { Text(stringResource(R.string.action_repair)) }
        }
    }
}
