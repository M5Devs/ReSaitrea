// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.settings

import android.content.Context
import com.m5dev.resaitrea.core.EncoderSettings

/** Everything the recorder reads at start time. */
data class AppSettings(
    val encoder: EncoderSettings = EncoderSettings(),
    val relayUrl: String = "",
    val relayToken: String = "",
    val liveMode: Boolean = false,
    val countdownSeconds: Int = 3,
    val floatingPill: Boolean = true,
    val facecam: Boolean = false,
    val facecamPercent: Float = 22f,
    val brush: Boolean = false,
    val internalAudio: Boolean = false,
    val recordMic: Boolean = true,
)

/**
 * Settings live in `SharedPreferences` so the foreground service and the Quick
 * Settings tile can start a recording without the activity being alive.
 */
object Prefs {
    private const val FILE = "resaitrea_settings"

    private const val KEY_WIDTH = "width"
    private const val KEY_HEIGHT = "height"
    private const val KEY_FPS = "fps"
    private const val KEY_BITRATE = "bitrate_kbps"
    private const val KEY_KEYFRAME = "keyframe_sec"
    private const val KEY_AUDIO = "audio_enabled"
    private const val KEY_AUDIO_BITRATE = "audio_bitrate"
    private const val KEY_SAMPLE_RATE = "sample_rate"
    private const val KEY_CHANNELS = "channels"
    private const val KEY_INTERNAL_AUDIO = "internal_audio"
    private const val KEY_MIC_GAIN = "mic_gain"
    private const val KEY_INTERNAL_GAIN = "internal_gain"
    private const val KEY_RELAY_URL = "relay_url"
    private const val KEY_RELAY_TOKEN = "relay_token"
    private const val KEY_LIVE = "live_mode"
    private const val KEY_COUNTDOWN = "countdown"
    private const val KEY_PILL = "floating_pill"
    private const val KEY_FACECAM = "facecam"
    private const val KEY_FACECAM_PERCENT = "facecam_percent"
    private const val KEY_BRUSH = "brush"
    private const val KEY_RECORD_MIC = "record_mic"

    fun load(context: Context): AppSettings {
        val prefs = context.getSharedPreferences(FILE, Context.MODE_PRIVATE)
        val defaults = EncoderSettings()
        val encoder = EncoderSettings(
            width = prefs.getInt(KEY_WIDTH, defaults.width),
            height = prefs.getInt(KEY_HEIGHT, defaults.height),
            fps = prefs.getInt(KEY_FPS, defaults.fps),
            bitrateKbps = prefs.getInt(KEY_BITRATE, defaults.bitrateKbps),
            keyframeIntervalSec = prefs.getInt(KEY_KEYFRAME, defaults.keyframeIntervalSec),
            audioEnabled = prefs.getBoolean(KEY_AUDIO, defaults.audioEnabled),
            audioBitrateKbps = prefs.getInt(KEY_AUDIO_BITRATE, defaults.audioBitrateKbps),
            sampleRate = prefs.getInt(KEY_SAMPLE_RATE, defaults.sampleRate),
            channels = prefs.getInt(KEY_CHANNELS, defaults.channels),
            captureInternalAudio = prefs.getBoolean(KEY_INTERNAL_AUDIO, false),
            micGainPercent = prefs.getInt(KEY_MIC_GAIN, defaults.micGainPercent),
            internalGainPercent = prefs.getInt(KEY_INTERNAL_GAIN, defaults.internalGainPercent),
        ).validated()
        return AppSettings(
            encoder = encoder,
            relayUrl = prefs.getString(KEY_RELAY_URL, "") ?: "",
            relayToken = prefs.getString(KEY_RELAY_TOKEN, "") ?: "",
            liveMode = prefs.getBoolean(KEY_LIVE, false),
            countdownSeconds = prefs.getInt(KEY_COUNTDOWN, 3).coerceIn(0, 5),
            floatingPill = prefs.getBoolean(KEY_PILL, true),
            facecam = prefs.getBoolean(KEY_FACECAM, false),
            facecamPercent = prefs.getFloat(KEY_FACECAM_PERCENT, 22f),
            brush = prefs.getBoolean(KEY_BRUSH, false),
            internalAudio = encoder.captureInternalAudio,
            recordMic = prefs.getBoolean(KEY_RECORD_MIC, true),
        )
    }

    fun save(context: Context, settings: AppSettings) {
        val encoder = settings.encoder.validated()
        context.getSharedPreferences(FILE, Context.MODE_PRIVATE).edit().apply {
            putInt(KEY_WIDTH, encoder.width)
            putInt(KEY_HEIGHT, encoder.height)
            putInt(KEY_FPS, encoder.fps)
            putInt(KEY_BITRATE, encoder.bitrateKbps)
            putInt(KEY_KEYFRAME, encoder.keyframeIntervalSec)
            putBoolean(KEY_AUDIO, encoder.audioEnabled)
            putInt(KEY_AUDIO_BITRATE, encoder.audioBitrateKbps)
            putInt(KEY_SAMPLE_RATE, encoder.sampleRate)
            putInt(KEY_CHANNELS, encoder.channels)
            putBoolean(KEY_INTERNAL_AUDIO, settings.internalAudio)
            putInt(KEY_MIC_GAIN, encoder.micGainPercent)
            putInt(KEY_INTERNAL_GAIN, encoder.internalGainPercent)
            putString(KEY_RELAY_URL, settings.relayUrl)
            putString(KEY_RELAY_TOKEN, settings.relayToken)
            putBoolean(KEY_LIVE, settings.liveMode)
            putInt(KEY_COUNTDOWN, settings.countdownSeconds)
            putBoolean(KEY_PILL, settings.floatingPill)
            putBoolean(KEY_FACECAM, settings.facecam)
            putFloat(KEY_FACECAM_PERCENT, settings.facecamPercent)
            putBoolean(KEY_BRUSH, settings.brush)
            putBoolean(KEY_RECORD_MIC, settings.recordMic)
            apply()
        }
    }
}
