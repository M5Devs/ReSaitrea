// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.ui.theme

import android.app.Activity
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.SideEffect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat

// Mint and periwinkle: the same two accents the launcher and the OBS dock use.
private val Mint = Color(0xFF2ED3A5)
private val MintDark = Color(0xFF0E8C6C)
private val Periwinkle = Color(0xFF8AB4F8)
private val Ink = Color(0xFF0E1116)
private val Surface = Color(0xFF161B22)
private val SurfaceHigh = Color(0xFF1F262E)
private val Danger = Color(0xFFFF6B6B)

private val DarkScheme = darkColorScheme(
    primary = Mint,
    onPrimary = Ink,
    primaryContainer = MintDark,
    onPrimaryContainer = Color(0xFFE6FFF7),
    secondary = Periwinkle,
    onSecondary = Ink,
    background = Ink,
    onBackground = Color(0xFFE6EDF3),
    surface = Surface,
    onSurface = Color(0xFFE6EDF3),
    surfaceVariant = SurfaceHigh,
    onSurfaceVariant = Color(0xFFA8B3BD),
    error = Danger,
    onError = Ink,
)

private val LightScheme = lightColorScheme(
    primary = MintDark,
    onPrimary = Color.White,
    secondary = Color(0xFF3B6FBF),
    background = Color(0xFFF7F9FB),
    onBackground = Color(0xFF11161C),
    surface = Color.White,
    onSurface = Color(0xFF11161C),
    surfaceVariant = Color(0xFFE7EDF2),
    onSurfaceVariant = Color(0xFF4A555F),
    error = Color(0xFFB3261E),
)

private val ReSaitreaTypography = Typography(
    displaySmall = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 34.sp,
        letterSpacing = (-0.5).sp,
    ),
    headlineMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 24.sp,
    ),
    titleMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Medium,
        fontSize = 16.sp,
    ),
    bodyMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontSize = 14.sp,
        lineHeight = 20.sp,
    ),
    labelLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Medium,
        fontSize = 14.sp,
        letterSpacing = 0.2.sp,
    ),
)

@Composable
fun ReSaitreaTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    content: @Composable () -> Unit,
) {
    val scheme = if (darkTheme) DarkScheme else LightScheme
    val view = LocalView.current
    if (!view.isInEditMode) {
        SideEffect {
            val window = (view.context as? Activity)?.window ?: return@SideEffect
            WindowCompat.getInsetsController(window, view).apply {
                isAppearanceLightStatusBars = !darkTheme
            }
        }
    }
    @Suppress("UNUSED_EXPRESSION")
    LocalContext.current
    MaterialTheme(
        colorScheme = scheme,
        typography = ReSaitreaTypography,
        content = content,
    )
}
