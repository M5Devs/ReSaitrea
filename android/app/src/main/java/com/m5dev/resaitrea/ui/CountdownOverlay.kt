// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.draw.scale
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/**
 * 3-2-1 countdown shown after the tap and before the consent dialog, so the
 * user has time to switch to the screen they want to record.
 */
@Composable
fun CountdownOverlay(value: Int?, onCancel: () -> Unit) {
    AnimatedVisibility(
        visible = value != null && value > 0,
        enter = fadeIn() + scaleIn(initialScale = 0.7f),
        exit = fadeOut() + scaleOut(targetScale = 1.3f),
    ) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color(0xCC0A0D12))
                .clickable(onClick = onCancel),
            contentAlignment = Alignment.Center,
        ) {
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Box(
                    modifier = Modifier
                        .size(148.dp)
                        .background(Color(0x222ED3A5), CircleShape),
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        text = (value ?: 0).toString(),
                        fontSize = 64.sp,
                        modifier = Modifier.scale(1f),
                        fontWeight = FontWeight.Bold,
                        color = MaterialTheme.colorScheme.primary,
                        textAlign = TextAlign.Center,
                    )
                }
                Text(
                    text = "Switch to the screen you want to record",
                    style = MaterialTheme.typography.bodyMedium,
                    color = Color(0xFFE6EDF3),
                )
                Text(
                    text = "tap anywhere to cancel",
                    style = MaterialTheme.typography.bodyMedium,
                    color = Color(0xFF8A96A3),
                    modifier = Modifier.padding(top = 4.dp),
                )
            }
        }
    }
}
