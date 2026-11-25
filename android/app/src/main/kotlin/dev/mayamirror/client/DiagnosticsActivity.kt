package dev.mayamirror.client

import android.app.Activity
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.DisplayMetrics
import android.util.Log
import android.widget.ScrollView
import android.widget.TextView

/** Read-only device/decoder report, refreshed once per second. */
class DiagnosticsActivity : Activity() {
    private companion object {
        const val TAG = "MAYACLIENT"
        const val MIME = "video/hevc"
    }

    private lateinit var text: TextView
    private lateinit var report: CapsReport
    private lateinit var static: String
    private val handler = Handler(Looper.getMainLooper())
    private val refresh = object : Runnable {
        override fun run() {
            val d = display
            val cur = d?.mode
            val sb = StringBuilder(static)
            sb.append("\ncurrent mode: ")
            if (cur != null) sb.append("id=${cur.modeId} ${cur.physicalWidth}x${cur.physicalHeight}@${cur.refreshRate}")
            sb.append("\n\n").append(runCatching { NativeBridge.lastStatsLine() }.getOrDefault("(native not loaded)"))
            text.text = sb.toString()
            handler.postDelayed(this, 1000)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        text = TextView(this).apply {
            setTextIsSelectable(true)
            typeface = android.graphics.Typeface.MONOSPACE
            textSize = 13f
            setPadding(24, 24, 24, 24)
        }
        setContentView(ScrollView(this).apply { addView(text) })

        val metrics = DisplayMetrics()
        @Suppress("DEPRECATION")
        windowManager.defaultDisplay.getRealMetrics(metrics)
        val d = display ?: windowManager.defaultDisplay
        report = CapsCollector.collect(d, metrics)
        val json = HelloJson.build(report)
        Log.i(TAG, "caps json: $json")
        static = buildStatic(json)
    }

    override fun onResume() {
        super.onResume()
        handler.post(refresh)
    }

    override fun onPause() {
        handler.removeCallbacks(refresh)
        super.onPause()
    }

    private fun buildStatic(json: String): String {
        val sb = StringBuilder()
        sb.append("device: ${Build.MANUFACTURER} ${Build.MODEL} (${Build.DEVICE})\n")
        sb.append("soc: ${Build.SOC_MANUFACTURER} ${Build.SOC_MODEL}\n")
        sb.append("android api ${Build.VERSION.SDK_INT}\n")
        sb.append("panel ${report.panelW}x${report.panelH} ppi=${report.panelPpiX10 / 10.0}\n\n")
        sb.append("display modes:\n")
        for (m in report.modes) sb.append("  id=${m.id} ${m.w}x${m.h}@${m.refreshHz}\n")
        val sel = DisplayModeSelector.select(report.modes, report.panelW, report.panelH)
        sb.append("selected mode: ${sel?.let { "id=${it.id} ${it.w}x${it.h}@${it.refreshHz}" } ?: "none (system default)"}\n\n")
        sb.append("decoder: ${report.selected.getOrNull(0)?.name ?: "none"}\n")
        sb.append("fallback: ${report.selected.getOrNull(1)?.name ?: "none"}\n\n")
        sb.append("hardware HEVC decoders:\n")
        val infos = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            .filter { !it.isEncoder && it.isHardwareAccelerated && !it.isAlias && MIME in it.supportedTypes.map { t -> t.lowercase() } }
        for (ci in infos) sb.append(describe(ci))
        sb.append("\ncaps json:\n$json\n")
        return sb.toString()
    }

    private fun describe(ci: MediaCodecInfo): String {
        val sb = StringBuilder("  ${ci.name}\n")
        try {
            val c = ci.getCapabilitiesForType(MIME)
            sb.append("    FEATURE_LowLatency: ${c.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)}\n")
            c.videoCapabilities?.let { v ->
                sb.append("    size: ${v.supportedWidths} x ${v.supportedHeights}\n")
                sb.append("    ${report.panelW}x${report.panelH}@60: ${v.areSizeAndRateSupported(report.panelW, report.panelH, 60.0)}\n")
                val pp = v.getSupportedPerformancePoints()
                sb.append("    performance points: ${pp?.joinToString("; ") ?: "none"}\n")
            }
            sb.append("    vendor params: ${vendorParameters(ci.name)}\n")
        } catch (e: Exception) {
            sb.append("    query failed: $e\n")
        }
        return sb.toString()
    }

    /** MediaCodec.getSupportedVendorParameters (API 31) needs a created, unconfigured codec instance. */
    private fun vendorParameters(name: String): String {
        var codec: MediaCodec? = null
        return try {
            codec = MediaCodec.createByCodecName(name)
            codec.supportedVendorParameters.sorted().joinToString(", ").ifEmpty { "none" }
        } catch (e: Exception) {
            "n/a ($e)"
        } finally {
            codec?.release()
        }
    }
}
