// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.trim

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.widget.MediaController
import android.widget.VideoView
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RangeSlider
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import com.m5dev.resaitrea.core.RecordingNaming
import com.m5dev.resaitrea.core.StatsFormat
import com.m5dev.resaitrea.core.TrimSpec
import com.m5dev.resaitrea.ui.theme.ReSaitreaTheme
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

/**
 * Quick trim: pick a range, keep the samples in it, save a new file next to the
 * original. No re-encode, so it finishes in a fraction of the clip length.
 */
class TrimActivity : ComponentActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        val uriString = intent.getStringExtra(EXTRA_URI)
        val displayName = intent.getStringExtra(EXTRA_NAME) ?: "recording"

        setContent {
            ReSaitreaTheme {
                if (uriString == null) {
                    Text("No recording selected")
                    return@ReSaitreaTheme
                }
                TrimScreen(
                    uri = Uri.parse(uriString),
                    displayName = displayName,
                    onDone = { finish() },
                )
            }
        }
    }

    companion object {
        const val EXTRA_URI = "uri"
        const val EXTRA_NAME = "name"
    }
}

@OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)
@Composable
private fun TrimScreen(uri: Uri, displayName: String, onDone: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    var sourceFile by remember { mutableStateOf<File?>(null) }
    var durationUs by remember { mutableStateOf(0L) }
    var range by remember { mutableStateOf(0f..1f) }
    var working by remember { mutableStateOf(false) }
    var resultMessage by remember { mutableStateOf<String?>(null) }

    androidx.compose.runtime.LaunchedEffect(uri) {
        val prepared = withContext(Dispatchers.IO) { prepareSource(context, uri) }
        sourceFile = prepared
        durationUs = prepared?.let { TrimEngine.durationUs(it) } ?: 0L
        range = 0f..1f
    }

    Scaffold(
        containerColor = MaterialTheme.colorScheme.background,
        topBar = {
            TopAppBar(
                title = { Text("Quick trim") },
                actions = { TextButton(onClick = onDone) { Text("Close") } },
            )
        },
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
                .padding(horizontal = 16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Card(
                shape = RoundedCornerShape(20.dp),
                colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
            ) {
                AndroidView(
                    modifier = Modifier
                        .fillMaxWidth()
                        .aspectRatio(9f / 16f),
                    factory = { ctx ->
                        VideoView(ctx).apply {
                            val controller = MediaController(ctx)
                            controller.setAnchorView(this)
                            setMediaController(controller)
                            setVideoURI(uri)
                            setOnPreparedListener { player ->
                                player.isLooping = true
                                seekTo(0)
                                start()
                            }
                        }
                    },
                )
            }

            Text(displayName, style = MaterialTheme.typography.titleMedium, maxLines = 1)
            Text(
                text = if (durationUs > 0) {
                    "${StatsFormat.mmss(durationUs / 1000)} total · keeps " +
                        StatsFormat.mmss(((range.endInclusive - range.start) * durationUs / 1000).toLong())
                } else {
                    "Reading the recording…"
                },
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )

            RangeSlider(
                value = range,
                onValueChange = { range = it },
                valueRange = 0f..1f,
                enabled = durationUs > 0 && !working,
            )

            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Button(
                    onClick = {
                        if (durationUs <= 0) return@Button
                        val spec = TrimSpec.create(
                            startUs = (range.start * durationUs).toLong(),
                            endUs = (range.endInclusive * durationUs).toLong(),
                            sourceDurationUs = durationUs,
                        ).getOrNull()
                        if (spec == null) {
                            resultMessage = "Pick at least a quarter of a second"
                            return@Button
                        }
                        working = true
                        resultMessage = null
                        scope.launch {
                            val message = withContext(Dispatchers.IO) {
                                trimAndSave(context, sourceFile, spec, displayName)
                            }
                            resultMessage = message
                            working = false
                        }
                    },
                    enabled = durationUs > 0 && !working,
                ) {
                    Text("Keep selection")
                }
                TextButton(onClick = { range = 0f..1f }, enabled = !working) {
                    Text("Reset")
                }
            }

            if (working) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    CircularProgressIndicator(modifier = Modifier.height(20.dp).aspectRatio(1f))
                    Text("Trimming…", style = MaterialTheme.typography.bodyMedium)
                }
            }
            resultMessage?.let { message ->
                Box(Modifier.fillMaxWidth()) {
                    Text(message, style = MaterialTheme.typography.bodyMedium)
                }
            }
            Spacer(Modifier.height(8.dp))
        }
    }
}

/** Copies the content Uri to a private file so MediaExtractor can read it. */
private fun prepareSource(context: android.content.Context, uri: Uri): File? = try {
    val directory = File(context.cacheDir, "trim").apply { mkdirs() }
    val target = File(directory, "source-${System.currentTimeMillis()}.mp4")
    context.contentResolver.openInputStream(uri)?.use { input ->
        target.outputStream().use { output -> input.copyTo(output) }
    }
    target.takeIf { it.length() > 0 }
} catch (error: Exception) {
    android.util.Log.e("ReSaitreaTrim", "cannot read $uri", error)
    null
}

private fun trimAndSave(
    context: android.content.Context,
    source: File?,
    spec: TrimSpec,
    displayName: String,
): String {
    if (source == null) return "Cannot read the recording"
    val output = File(source.parentFile, "trimmed-${System.currentTimeMillis()}.mp4")
    val progress = TrimEngine.trim(source, output, spec)
    val finished = progress.output ?: return progress.error ?: "Trim failed"
    val trimmedName = RecordingNaming.displayName(
        System.currentTimeMillis(),
        prefix = "ReSaitrea-trim",
    )
    // publish() moves the file into the gallery, so measure it first.
    val size = finished.length()
    val published = com.m5dev.resaitrea.capture.MediaStoreExport.publish(
        context,
        finished,
        trimmedName,
    )
    return if (published != null) {
        "Saved $trimmedName (${StatsFormat.humanBytes(size)} from $displayName)"
    } else {
        "Could not save the trimmed clip"
    }
}
