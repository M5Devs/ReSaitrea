// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.overlay

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.view.MotionEvent
import android.view.View
import kotlin.math.hypot

/**
 * Screen brush: a transparent overlay that turns finger drags into strokes.
 *
 * The strokes are ordinary window content, so `MediaProjection` records them
 * exactly where the viewer sees them - no compositing step, no extra encoder.
 * Touch input is consumed while the brush is on, which is why it is toggled from
 * the pill rather than always listening.
 */
class ScreenBrushView(
    context: Context,
    private val onStrokeFinished: (() -> Unit)? = null,
) : View(context) {

    private class Stroke(val path: Path, val paint: Paint)

    private val strokes = ArrayList<Stroke>(32)
    private var current: Stroke? = null
    private val density = resources.displayMetrics.density

    private val baseWidth = 6f * density

    init {
        setBackgroundColor(Color.TRANSPARENT)
        isClickable = true
        isFocusable = false
    }

    var brushColor: Int = Color.parseColor("#FFFF5252")
        set(value) {
            field = value
            invalidate()
        }

    var brushWidth: Float = baseWidth
        set(value) {
            field = value.coerceIn(1f, 60f * density)
        }

    fun undo() {
        if (strokes.isNotEmpty()) {
            strokes.removeLastOrNull()
            invalidate()
        }
    }

    fun clear() {
        strokes.clear()
        current = null
        invalidate()
    }

    val isEmpty: Boolean get() = strokes.isEmpty() && current == null

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> startStroke(event.x, event.y)
            MotionEvent.ACTION_MOVE -> {
                for (index in 0 until event.historySize) {
                    extendStroke(event.getHistoricalX(index), event.getHistoricalY(index))
                }
                extendStroke(event.x, event.y)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                current = null
                onStrokeFinished?.invoke()
                performClick()
            }
        }
        invalidate()
        return true
    }

    override fun performClick(): Boolean {
        super.performClick()
        return true
    }

    private fun startStroke(x: Float, y: Float) {
        val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = brushColor
            style = Paint.Style.STROKE
            strokeWidth = brushWidth
            strokeCap = Paint.Cap.ROUND
            strokeJoin = Paint.Join.ROUND
        }
        val path = Path().apply { moveTo(x, y) }
        val stroke = Stroke(path, paint)
        strokes.add(stroke)
        current = stroke
        lastX = x
        lastY = y
    }

    private fun extendStroke(x: Float, y: Float) {
        val stroke = current ?: return
        // Ignore sub-pixel jitter so the path stays smooth.
        if (hypot(x - lastX, y - lastY) < 1.5f) return
        stroke.path.lineTo(x, y)
        lastX = x
        lastY = y
    }

    private var lastX = 0f
    private var lastY = 0f

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        synchronized(strokes) {
            for (stroke in strokes) {
                canvas.drawPath(stroke.path, stroke.paint)
            }
        }
    }
}
