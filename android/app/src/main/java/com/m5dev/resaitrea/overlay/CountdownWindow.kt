// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.overlay

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.WindowManager

/**
 * The 3-2-1 countdown drawn in an overlay window.
 *
 * It has to be a window rather than an in-app composable because the user is
 * often switching to the app they want to record: an overlay shows on whatever
 * screen is in front, and it is *not* part of the take because capture only
 * starts after the last tick.
 */
class CountdownWindow(private val context: Context) {

    private val handler = Handler(Looper.getMainLooper())
    private var view: CountdownView? = null
    private var manager: WindowManager? = null

    val isShowing: Boolean get() = view != null

    /** Shows the countdown; [onTick] gets 3, 2, 1 and then 0 when it is done. */
    fun start(seconds: Int, onTick: (Int) -> Unit, onFinished: () -> Unit): Boolean {
        if (seconds <= 0) {
            onFinished()
            return false
        }
        val windowManager = context.getSystemService(WindowManager::class.java) ?: return false
        if (!android.provider.Settings.canDrawOverlays(context)) {
            Log.w(TAG, "no overlay permission: the countdown stays in the app window")
            return false
        }
        val countdown = CountdownView(context).apply { value = seconds }
        val layout = WindowManager.LayoutParams(
            WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or
                WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS,
            android.graphics.PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = Gravity.CENTER
            alpha = 0.92f
        }
        return try {
            windowManager.addView(countdown, layout)
            manager = windowManager
            view = countdown
            onTick(seconds)
            tick(countdown, seconds, onTick, onFinished)
            true
        } catch (error: Exception) {
            // Never swallow: a missing countdown is what made the first tap
            // look like nothing happened.
            Log.e(TAG, "cannot add the countdown window", error)
            remove()
            false
        }
    }

    private fun tick(
        view: CountdownView,
        remaining: Int,
        onTick: (Int) -> Unit,
        onFinished: () -> Unit,
    ) {
        handler.postDelayed({
            val next = remaining - 1
            if (next <= 0) {
                remove()
                onTick(0)
                onFinished()
            } else {
                view.value = next
                onTick(next)
                tick(view, next, onTick, onFinished)
            }
        }, 1_000L)
    }

    fun remove() {
        handler.removeCallbacksAndMessages(null)
        val current = view ?: return
        val windowManager = manager
        view = null
        manager = null
        runCatching { windowManager?.removeView(current) }
            .onFailure { Log.w(TAG, "removing the countdown window failed", it) }
    }

    @SuppressLint("ViewConstructor")
    private class CountdownView(context: Context) : View(context) {
        var value: Int = 0
            set(newValue) {
                field = newValue
                invalidate()
            }

        private val scrim = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(140, 10, 13, 18) }
        private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.parseColor("#FF2ED3A5")
            style = Paint.Style.STROKE
            strokeWidth = 8f * resources.displayMetrics.density
        }
        private val number = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            textAlign = Paint.Align.CENTER
            typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD)
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), scrim)
            val radius = minOf(width, height) * 0.16f
            val centreX = width / 2f
            val centreY = height / 2f
            canvas.drawCircle(centreX, centreY, radius, ring)
            number.textSize = radius * 1.1f
            val baseline = centreY - (number.descent() + number.ascent()) / 2f
            canvas.drawText(value.toString(), centreX, baseline, number)
            val captionPaint = Paint(number).apply {
                textSize = radius * 0.16f
                color = Color.parseColor("#FFE6EDF3")
                typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.NORMAL)
            }
            canvas.drawText(
                "Switch to the screen you want to record",
                centreX,
                centreY + radius * 1.45f,
                captionPaint,
            )
            val bounds = RectF(0f, 0f, 0f, 0f)
            canvas.drawRect(bounds, Paint())
        }
    }

    companion object {
        private const val TAG = "ReSaitreaCountdown"
    }
}
