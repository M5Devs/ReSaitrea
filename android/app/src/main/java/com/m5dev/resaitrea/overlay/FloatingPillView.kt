// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.overlay

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import kotlin.math.abs

/**
 * The floating control pill.
 *
 * Drawn by hand instead of inflated from XML: it must stay a fixed, tinted shape
 * regardless of the user's theme, and the hit areas have to line up with the
 * drag gesture. Collapsed it is a small round handle; tapping it expands the
 * actions, dragging it moves the pill and snaps it to the nearest edge.
 */
class FloatingPillView(
    context: Context,
    private val callbacks: Callbacks,
) : View(context) {

    interface Callbacks {
        fun onTogglePause()
        fun onStop()
        fun onToggleBrush(active: Boolean)
        fun onToggleFacecam(active: Boolean)
    }

    private val density = resources.displayMetrics.density
    private fun dp(value: Float): Float = value * density

    private val pillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.parseColor("#EE0E1116") }
    private val accentPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.parseColor("#FF2ED3A5") }
    private val recordPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.parseColor("#FFFF6B6B") }
    private val idlePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.parseColor("#FF6B7784") }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#FFE6EDF3")
        textSize = dp(11f)
        typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD)
        textAlign = Paint.Align.CENTER
    }

    private val bounds = RectF()
    private val paths = ArrayList<RectF>(4)

    var recording: Boolean = false
        set(value) {
            field = value
            invalidate()
        }

    var paused: Boolean = false
        set(value) {
            field = value
            invalidate()
        }

    var brushActive: Boolean = false
        set(value) {
            field = value
            invalidate()
        }

    var facecamActive: Boolean = false
        set(value) {
            field = value
            invalidate()
        }

    var elapsedMs: Long = 0
        set(value) {
            field = value
            invalidate()
        }

    private var expanded = false
    private var dragOffsetX = 0f
    private var dragOffsetY = 0f
    private var downRawX = 0f
    private var downRawY = 0f
    private var startX = 0f
    private var startY = 0f
    private var dragging = false

    private val collapsedSize = dp(52f)
    private val expandedWidth = dp(216f)
    private val expandedHeight = dp(56f)

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        setMeasuredDimension(
            (if (expanded) expandedWidth else collapsedSize).toInt(),
            (if (expanded) expandedHeight else collapsedSize).toInt(),
        )
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        paths.clear()
        bounds.set(0f, 0f, width.toFloat(), height.toFloat())
        val radius = height / 2f
        canvas.drawRoundRect(bounds, radius, radius, pillPaint)

        if (!expanded) {
            val centreX = width / 2f
            val centreY = height / 2f
            val dot = dp(9f)
            val dotPaint = when {
                paused -> idlePaint
                recording -> recordPaint
                else -> accentPaint
            }
            canvas.drawCircle(centreX, centreY - (if (recording) dp(7f) else 0f), dot, dotPaint)
            if (recording) {
                val label = formatElapsed(elapsedMs)
                canvas.drawText(label, centreX, centreY + dp(13f), textPaint)
            }
            return
        }

        // Expanded: pause/resume, stop, brush, facecam, plus the timer on the left.
        val iconsWidth = width - dp(72f)
        val slot = iconsWidth / 4f
        var x = dp(8f) + slot / 2f
        val centreY = height / 2f

        canvas.drawText(formatElapsed(elapsedMs), x, centreY + dp(4f), textPaint)
        paths.add(RectF(x - slot / 2f, 0f, x + slot / 2f, height.toFloat()))
        x += slot

        // Pause / resume
        if (paused) {
            val triangle = Path().apply {
                moveTo(x - dp(4f), centreY - dp(6f))
                lineTo(x + dp(6f), centreY)
                lineTo(x - dp(4f), centreY + dp(6f))
                close()
            }
            canvas.drawPath(triangle, accentPaint)
        } else {
            canvas.drawRect(x - dp(5f), centreY - dp(6f), x - dp(1.5f), centreY + dp(6f), textPaint)
            canvas.drawRect(x + dp(1.5f), centreY - dp(6f), x + dp(5f), centreY + dp(6f), textPaint)
        }
        paths.add(RectF(x - slot / 2f, 0f, x + slot / 2f, height.toFloat()))
        x += slot

        // Stop
        canvas.drawRect(
            x - dp(5.5f), centreY - dp(5.5f), x + dp(5.5f), centreY + dp(5.5f),
            if (recording) recordPaint else idlePaint,
        )
        paths.add(RectF(x - slot / 2f, 0f, x + slot / 2f, height.toFloat()))
        x += slot

        // Brush: a pen nib, tinted when active.
        val brushPaint = if (brushActive) accentPaint else textPaint
        val nib = Path().apply {
            moveTo(x - dp(5f), centreY + dp(6f))
            lineTo(x + dp(2f), centreY - dp(6f))
            lineTo(x + dp(6f), centreY - dp(2f))
            lineTo(x - dp(1f), centreY + dp(6f))
            close()
        }
        canvas.drawPath(nib, brushPaint)
        paths.add(RectF(x - slot / 2f, 0f, x + slot / 2f, height.toFloat()))
        x += slot

        // Facecam: a lens circle with a person dot.
        val camPaint = if (facecamActive) accentPaint else textPaint
        canvas.drawCircle(x, centreY, dp(6f), camPaint)
        canvas.drawCircle(x, centreY, dp(2.2f), pillPaint)
        paths.add(RectF(x - slot / 2f, 0f, x + slot / 2f, height.toFloat()))
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                downRawX = event.rawX
                downRawY = event.rawY
                startX = x
                startY = y
                dragging = false
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val dx = event.rawX - downRawX
                val dy = event.rawY - downRawY
                if (!dragging && (abs(dx) > dp(6f) || abs(dy) > dp(6f))) {
                    dragging = true
                }
                if (dragging) {
                    x = startX + dx
                    y = startY + dy
                    return true
                }
            }
            MotionEvent.ACTION_UP -> {
                if (dragging) {
                    snapToEdge()
                } else {
                    handleTap(event.x, event.y)
                }
                return true
            }
            MotionEvent.ACTION_CANCEL -> return true
        }
        return super.onTouchEvent(event)
    }

    private fun handleTap(localX: Float, localY: Float) {
        if (!expanded) {
            expanded = true
            requestLayout()
            return
        }
        val index = paths.indexOfFirst { it.contains(localX, localY) }
        when (index) {
            1 -> callbacks.onTogglePause()
            2 -> callbacks.onStop()
            3 -> {
                brushActive = !brushActive
                callbacks.onToggleBrush(brushActive)
            }
            4 -> {
                facecamActive = !facecamActive
                callbacks.onToggleFacecam(facecamActive)
            }
            0 -> collapse()
        }
        invalidate()
    }

    fun collapse() {
        expanded = false
        requestLayout()
    }

    private fun snapToEdge() {
        val parentWidth = (parent as? View)?.width ?: resources.displayMetrics.widthPixels
        val centre = parentWidth / 2f
        x = if (x + width / 2f < centre) dp(8f) else parentWidth - width - dp(8f)
        val maxY = resources.displayMetrics.heightPixels - height - dp(48f)
        y = y.coerceIn(dp(24f), maxY.coerceAtLeast(0f))
    }

    companion object {
        fun formatElapsed(elapsedMs: Long): String {
            val totalSeconds = elapsedMs.coerceAtLeast(0) / 1000
            val minutes = totalSeconds / 60
            val seconds = totalSeconds % 60
            return String.format(java.util.Locale.US, "%02d:%02d", minutes, seconds)
        }

        fun elapsedFrom(startedAtElapsedMs: Long): Long =
            (SystemClock.elapsedRealtime() - startedAtElapsedMs).coerceAtLeast(0)
    }
}
