package dev.mayamirror.probe

import android.graphics.SurfaceTexture
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.view.Display
import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject

object Caps {
    val MODES = arrayOf(intArrayOf(2944, 1840), intArrayOf(2208, 1380), intArrayOf(1960, 1224), intArrayOf(1472, 920))
    val MIMES = arrayOf("video/hevc", "video/av01", "video/avc")

    fun displayJson(d: Display): JSONObject {
        val o = JSONObject()
        val arr = JSONArray()
        for (m in d.supportedModes) arr.put(modeJson(m))
        o.put("supportedModes", arr)
        o.put("current", modeJson(d.mode))
        return o
    }

    fun modeJson(m: Display.Mode) = JSONObject()
        .put("id", m.modeId).put("w", m.physicalWidth).put("h", m.physicalHeight)
        .put("refresh", m.refreshRate.toDouble())

    fun decoders(mime: String): List<MediaCodecInfo> =
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { ci ->
            !ci.isEncoder && ci.supportedTypes.any { it.equals(mime, true) }
        }

    /** Default = first HW, non-alias decoder that is not a ".lowlatency" variant; else first HW non-alias. */
    fun pickDecoder(mime: String, forced: String?): String {
        if (!forced.isNullOrEmpty()) return forced
        val hw = decoders(mime).filter { it.isHardwareAccelerated && !it.isAlias }
        return (hw.firstOrNull { !it.name.contains("lowlatency", true) } ?: hw.firstOrNull())?.name
            ?: throw IllegalStateException("no HW decoder for $mime")
    }

    fun run(display: Display): JSONObject {
        val root = JSONObject()
        root.put("build", JSONObject().put("MODEL", Build.MODEL).put("SOC_MODEL", Build.SOC_MODEL)
            .put("SDK_INT", Build.VERSION.SDK_INT).put("DISPLAY", Build.DISPLAY))
        root.put("display", displayJson(display))
        val mimes = JSONObject()
        for (mime in MIMES) {
            val arr = JSONArray()
            for (ci in decoders(mime)) arr.put(decoder(ci, mime))
            mimes.put(mime, arr)
        }
        root.put("mimes", mimes)
        return root
    }

    private fun rng(r: android.util.Range<Int>) = JSONArray().put(r.lower).put(r.upper)

    private fun decoder(ci: MediaCodecInfo, mime: String): JSONObject {
        val o = JSONObject()
        o.put("name", ci.name).put("canonicalName", ci.canonicalName)
            .put("isHardwareAccelerated", ci.isHardwareAccelerated).put("isSoftwareOnly", ci.isSoftwareOnly)
            .put("isVendor", ci.isVendor).put("isAlias", ci.isAlias)
        try {
            val c = ci.getCapabilitiesForType(mime)
            val v = c.videoCapabilities!!
            o.put("supportedWidths", rng(v.supportedWidths)).put("supportedHeights", rng(v.supportedHeights))
            o.put("maxInstances", c.maxSupportedInstances)
            o.put("FEATURE_LowLatency", c.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency))
            o.put("FEATURE_LowLatency_required", c.isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency))
            o.put("FEATURE_AdaptivePlayback", c.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_AdaptivePlayback))
            val pl = JSONArray()
            for (p in c.profileLevels) pl.put("${p.profile}/${p.level}")
            o.put("profileLevels", pl)
            val pps = v.supportedPerformancePoints
            o.put("performancePoints", JSONArray().apply { pps?.forEach { put(it.toString()) } })
            val modes = JSONArray()
            for (m in MODES) {
                val w = m[0]; val h = m[1]
                val mo = JSONObject().put("w", w).put("h", h)
                try { mo.put("areSizeAndRateSupported60", v.areSizeAndRateSupported(w, h, 60.0)) }
                catch (e: Throwable) { mo.put("areSizeAndRateSupported60", "ERR " + e) }
                try {
                    val r = v.getAchievableFrameRatesFor(w, h)
                    mo.put("achievableFps", if (r == null) JSONObject.NULL else JSONArray().put(r.lower).put(r.upper))
                } catch (e: Throwable) { mo.put("achievableFps", "ERR " + e) }
                try {
                    val pt = MediaCodecInfo.VideoCapabilities.PerformancePoint(w, h, 60)
                    mo.put("perfPointCovers60", pps?.any { it.covers(pt) } ?: JSONObject.NULL)
                } catch (e: Throwable) { mo.put("perfPointCovers60", "ERR " + e) }
                modes.put(mo)
            }
            o.put("modes", modes)
        } catch (e: Throwable) { o.put("capsError", e.toString()) }

        if (ci.isHardwareAccelerated) {
            val vp = JSONObject()
            var codec: MediaCodec? = null
            val st = SurfaceTexture(0)
            val sf = Surface(st)
            try {
                val v = ci.getCapabilitiesForType(mime).videoCapabilities!!
                var w = 2944; var h = 1840
                if (!v.isSizeSupported(w, h)) { w = v.supportedWidths.upper; h = v.getSupportedHeightsFor(w).upper }
                vp.put("configuredSize", "${w}x${h}")
                codec = MediaCodec.createByCodecName(ci.name)
                codec.configure(MediaFormat.createVideoFormat(mime, w, h), sf, null, 0)
                val names = codec.supportedVendorParameters
                val arr = JSONArray()
                for (n in names) {
                    val d = codec.getParameterDescriptor(n)
                    arr.put(JSONObject().put("name", n).put("type", d?.type ?: JSONObject.NULL))
                }
                vp.put("params", arr)
            } catch (e: Throwable) { vp.put("error", e.toString()) }
            finally {
                try { codec?.release() } catch (_: Throwable) {}
                sf.release(); st.release()
            }
            o.put("vendorParameters", vp)
        }
        return o
    }
}
