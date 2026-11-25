package dev.mayamirror.client

import android.app.Activity
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.DisplayMetrics
import android.util.Log
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import kotlin.math.roundToInt

/**
 * Full-screen SurfaceView host. Deliberately has NO touch listener: touch input is never sent to
 * the PC (zoom/pan arrive in S12).
 */
class MainActivity : Activity(), SurfaceHolder.Callback {
    private companion object {
        const val TAG = "MAYACLIENT"
        const val MODE_LOG_DELAY_MS = 1500L
    }

    private var capsJson: String = ""
    private var selectedMode: ModeInfo? = null
    private val handler = Handler(Looper.getMainLooper())
    private val logMode = Runnable { reportDisplayMode() }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.also {
            it.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }

        val view = SurfaceView(this)
        view.holder.addCallback(this)
        setContentView(view)

        WindowInsetsControllerCompat(window, view).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        val metrics = DisplayMetrics()
        @Suppress("DEPRECATION")
        windowManager.defaultDisplay.getRealMetrics(metrics)
        val display = display ?: windowManager.defaultDisplay
        val report = CapsCollector.collect(display, metrics)
        selectedMode = DisplayModeSelector.select(report.modes, report.panelW, report.panelH)
        selectedMode?.let { mode ->
            window.attributes = window.attributes.also { it.preferredDisplayModeId = mode.id }
        }
        capsJson = HelloJson.build(report)
        Log.i(TAG, "caps json: $capsJson")
    }

    override fun onStart() {
        super.onStart()
        if (!NativeBridge.start(capsJson)) Log.e(TAG, "NativeBridge.start failed")
        selectedMode?.let {
            val (w, h) = HelloJson.landscapePanel(it.w, it.h)
            NativeBridge.setDisplayMode(w, h, it.refreshHz.roundToInt())
        }
        handler.postDelayed(logMode, MODE_LOG_DELAY_MS)
    }

    override fun onStop() {
        handler.removeCallbacks(logMode)
        NativeBridge.stop()
        super.onStop()
    }

    private fun reportDisplayMode() {
        val d = display ?: return
        val m = d.mode
        val (w, h) = HelloJson.landscapePanel(m.physicalWidth, m.physicalHeight)
        Log.i(TAG, "display mode id=${m.modeId} ${w}x$h@${m.refreshRate}")
        NativeBridge.setDisplayMode(w, h, m.refreshRate.roundToInt())
    }

    override fun surfaceCreated(holder: SurfaceHolder) = NativeBridge.surfaceCreated(holder.surface)

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = Unit

    override fun surfaceDestroyed(holder: SurfaceHolder) = NativeBridge.surfaceDestroyed()
}
