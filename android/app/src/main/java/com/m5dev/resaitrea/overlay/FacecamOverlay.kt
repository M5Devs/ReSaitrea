// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

package com.m5dev.resaitrea.overlay

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import androidx.camera.core.CameraSelector
import androidx.camera.core.Preview
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.LifecycleRegistry
import com.m5dev.resaitrea.core.OverlayGeometry
import kotlin.math.abs

/**
 * Facecam bubble: a rounded CameraX preview floating above the app.
 *
 * `MediaProjection` captures the whole display, so the bubble is recorded
 * exactly where the user drags it. The preview runs off a private
 * [LifecycleRegistry] because a Service has no lifecycle for CameraX to bind to.
 */
class FacecamOverlay(private val context: Context) {

    private val lifecycleOwner = PrivateLifecycleOwner()
    private var windowManager: WindowManager? = null
    private var root: FrameLayout? = null
    private var previewView: PreviewView? = null
    private var provider: ProcessCameraProvider? = null
    private var params: WindowManager.LayoutParams? = null
    private var sizePx = 0

    val isShowing: Boolean get() = root != null

    @SuppressLint("ClickableViewAccessibility")
    fun show(percentOfShortEdge: Float = 22f): Boolean {
        if (root != null) return true
        val manager = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
        windowManager = manager

        val metrics = context.resources.displayMetrics
        val geometry = OverlayGeometry(metrics.widthPixels, metrics.heightPixels)
        sizePx = geometry.facecamSize(percentOfShortEdge)

        val container = FrameLayout(context).apply {
            background = GradientDrawable().apply {
                cornerRadius = sizePx / 2f
                setColor(Color.parseColor("#E60E1116"))
                setStroke((2 * metrics.density).toInt(), Color.parseColor("#FF2ED3A5"))
            }
            clipToOutline = true
        }
        val preview = PreviewView(context).apply {
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            )
            scaleType = PreviewView.ScaleType.FILL_CENTER
            implementationMode = PreviewView.ImplementationMode.COMPATIBLE
        }
        container.addView(preview)
        previewView = preview

        val layoutParams = WindowManager.LayoutParams(
            sizePx,
            sizePx,
            WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS,
            android.graphics.PixelFormat.TRANSLUCENT,
        ).apply {
            gravity = Gravity.TOP or Gravity.START
            x = metrics.widthPixels - sizePx - (16 * metrics.density).toInt()
            y = (120 * metrics.density).toInt()
            if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.P) {
                setTitle("resaitrea-facecam")
            }
        }
        params = layoutParams

        enableDrag(container, manager, layoutParams)

        try {
            manager.addView(container, layoutParams)
        } catch (error: Exception) {
            root = null
            return false
        }
        root = container
        lifecycleOwner.onCreate()
        bindCamera(preview)
        return true
    }

    private fun bindCamera(preview: PreviewView) {
        val future = ProcessCameraProvider.getInstance(context)
        future.addListener({
            try {
                val cameraProvider = future.get()
                provider = cameraProvider
                val previewUseCase = Preview.Builder().build().also {
                    it.setSurfaceProvider(preview.surfaceProvider)
                }
                cameraProvider.unbindAll()
                cameraProvider.bindToLifecycle(
                    lifecycleOwner,
                    CameraSelector.DEFAULT_FRONT_CAMERA,
                    previewUseCase,
                )
            } catch (error: Exception) {
                // No camera permission or no front camera: keep the bubble empty
                // rather than killing the recording.
                android.util.Log.w(TAG, "facecam preview unavailable", error)
            }
        }, ContextCompat.getMainExecutor(context))
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun enableDrag(
        view: View,
        manager: WindowManager,
        layoutParams: WindowManager.LayoutParams,
    ) {
        var downX = 0f
        var downY = 0f
        var startX = 0
        var startY = 0
        var dragging = false
        view.setOnTouchListener { _, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downX = event.rawX
                    downY = event.rawY
                    startX = layoutParams.x
                    startY = layoutParams.y
                    dragging = false
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downX
                    val dy = event.rawY - downY
                    if (!dragging && (abs(dx) > 8f || abs(dy) > 8f)) dragging = true
                    if (dragging) {
                        val metrics = context.resources.displayMetrics
                        val geometry = OverlayGeometry(metrics.widthPixels, metrics.heightPixels)
                        val (x, y) = geometry.clampTopLeft(
                            startX + dx,
                            startY + dy,
                            sizePx,
                            sizePx,
                        )
                        layoutParams.x = x.toInt()
                        layoutParams.y = y.toInt()
                        runCatching { manager.updateViewLayout(view, layoutParams) }
                    }
                    true
                }
                else -> true
            }
        }
    }

    fun hide() {
        val view = root ?: return
        provider?.unbindAll()
        provider = null
        runCatching { windowManager?.removeView(view) }
        root = null
        previewView = null
        params = null
        lifecycleOwner.onDestroy()
    }

    private class PrivateLifecycleOwner : LifecycleOwner {
        private val registry = LifecycleRegistry(this)
        override val lifecycle: Lifecycle get() = registry
        fun onCreate() = registry.handleLifecycleEvent(Lifecycle.Event.ON_CREATE)
        fun onDestroy() = registry.handleLifecycleEvent(Lifecycle.Event.ON_DESTROY)
    }

    companion object {
        private const val TAG = "ReSaitreaFacecam"
    }
}
