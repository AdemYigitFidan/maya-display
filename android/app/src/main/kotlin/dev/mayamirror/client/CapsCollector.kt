package dev.mayamirror.client

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.util.DisplayMetrics
import android.util.Log
import android.view.Display
import kotlin.math.roundToInt

/** Gathers display modes and MediaCodecList decoders (REGULAR_CODECS). Android-dependent; not JVM-tested. */
object CapsCollector {
    private const val TAG = "MAYACLIENT"
    private val MIMES = listOf("video/hevc", "video/av01", "video/avc")

    fun collect(display: Display, metrics: DisplayMetrics): CapsReport {
        val mode = display.mode
        val modes = display.supportedModes.map {
            ModeInfo(it.modeId, it.physicalWidth, it.physicalHeight, it.refreshRate)
        }
        val codecs = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            .filter { !it.isEncoder }
            .mapNotNull { toCodecInfo(it) }
        val (panelW, panelH) = HelloJson.landscapePanel(mode.physicalWidth, mode.physicalHeight)
        val selected = DecoderSelector.selectAll(codecs, "video/hevc", panelW, panelH).take(2)
        return CapsReport(
            androidApi = Build.VERSION.SDK_INT,
            panelW = panelW,
            panelH = panelH,
            panelPpiX10 = (metrics.xdpi * 10).roundToInt(),
            modes = modes,
            codecs = codecs,
            selected = selected,
        )
    }

    private fun toCodecInfo(ci: MediaCodecInfo): CodecInfo? {
        val mimes = ci.supportedTypes.map { it.lowercase() }.filter { it in MIMES }.toSet()
        if (mimes.isEmpty()) return null
        var lowLatency = false
        var maxW = 0
        var maxH = 0
        for (m in mimes) {
            try {
                val c = ci.getCapabilitiesForType(m)
                if (c.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)) lowLatency = true
                val v = c.videoCapabilities ?: continue
                if (m == "video/hevc") { maxW = v.supportedWidths.upper; maxH = v.supportedHeights.upper }
                else if (maxW == 0) { maxW = v.supportedWidths.upper; maxH = v.supportedHeights.upper }
            } catch (e: Exception) { Log.w(TAG, "caps query failed for ${ci.name} $m", e) }
        }
        return CodecInfo(
            name = ci.name,
            mimes = mimes,
            isHardware = ci.isHardwareAccelerated,
            isAlias = ci.isAlias,
            lowLatencyFeature = lowLatency,
            supports = { mime, w, h, fps ->
                try {
                    ci.getCapabilitiesForType(mime.lowercase()).videoCapabilities?.areSizeAndRateSupported(w, h, fps) ?: false
                } catch (e: Exception) { Log.w(TAG, "size/rate query failed for ${ci.name}", e); false }
            },
            maxW = maxW,
            maxH = maxH,
        )
    }
}
