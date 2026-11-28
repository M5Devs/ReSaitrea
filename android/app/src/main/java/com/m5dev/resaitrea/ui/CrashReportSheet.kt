// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import android.content.Intent
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.rememberModalBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.unit.dp
import com.m5dev.resaitrea.core.CrashReport

/**
 * Offers the last crash: read it, send it, copy it, or throw it away.
 *
 * The body is already redacted by `CrashReportStore`, so "Send" and "Copy" hand
 * out exactly the text shown here - the user never shares something they have
 * not seen.
 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun CrashReportSheet(
    report: CrashReport,
    onDismiss: () -> Unit,
) {
    val context = LocalContext.current
    val clipboard = LocalClipboardManager.current
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    val preview = remember(report.id) {
        // The stack can be long; the sheet shows the head and the full report
        // is what Send/Copy use.
        report.text.lineSequence().take(40).joinToString("\n")
    }

    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheetState) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp)
                .padding(bottom = 24.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Text("ReSaitrea stopped unexpectedly", style = MaterialTheme.typography.titleMedium)
            Text(
                "The report below has URLs, tokens and keys removed. Nothing is sent " +
                    "until you choose to share it.",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Text(
                preview,
                style = MaterialTheme.typography.bodySmall,
                fontFamily = androidx.compose.ui.text.font.FontFamily.Monospace,
                modifier = Modifier
                    .fillMaxWidth()
                    .heightIn(max = 260.dp)
                    .verticalScroll(rememberScrollState()),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button(
                    onClick = { share(context, report) },
                    modifier = Modifier.weight(1f),
                ) { Text("Send") }
                OutlinedButton(
                    onClick = { clipboard.setText(AnnotatedString(report.text)) },
                    modifier = Modifier.weight(1f),
                ) { Text("Copy") }
            }
            TextButton(onClick = onDismiss, modifier = Modifier.fillMaxWidth()) {
                Text("Dismiss")
            }
        }
    }
}

private fun share(context: android.content.Context, report: CrashReport) {
    val intent = Intent(Intent.ACTION_SEND).apply {
        type = "text/plain"
        putExtra(Intent.EXTRA_SUBJECT, "ReSaitrea crash report ${report.id}")
        putExtra(Intent.EXTRA_TEXT, report.text)
    }
    context.startActivity(Intent.createChooser(intent, "Send crash report"))
}
