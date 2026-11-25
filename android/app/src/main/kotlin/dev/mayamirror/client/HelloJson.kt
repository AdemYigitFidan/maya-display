package dev.mayamirror.client

import kotlin.math.roundToInt

data class CapsReport(
    val androidApi: Int,
    val panelW: Int,
    val panelH: Int,
    val panelPpiX10: Int,
    val modes: List<ModeInfo>,
    val codecs: List<CodecInfo>,
    val selected: List<CodecInfo>,
)

/** Builds the HELLO capabilities JSON (schema shared with native parse_hello_caps). Pure Kotlin. */
object HelloJson {
    private const val CAP_NATIVE60 = 1   // MAYA_CAP_NATIVE60
    private const val CAP_LOW_LATENCY = 2 // MAYA_CAP_LOW_LATENCY
    private const val MAX_REFRESH = 8
    private const val MAX_CODECS = 8

    private val FOURCC = listOf("video/hevc" to "hvc1", "video/av01" to "av01", "video/avc" to "avc1")

    /** Panel size in landscape order (app is landscape-only; Display.Mode reports natural, portrait, orientation). */
    fun landscapePanel(w: Int, h: Int): Pair<Int, Int> = Pair(maxOf(w, h), minOf(w, h))

    fun build(r: CapsReport): String {
        val refresh = r.modes
            .filter { (it.w == r.panelW && it.h == r.panelH) || (it.w == r.panelH && it.h == r.panelW) }
            .map { (it.refreshHz * 100).roundToInt() }
            .distinct().sortedDescending().take(MAX_REFRESH)

        val codecs = ArrayList<String>()
        for ((mime, fourcc) in FOURCC) {
            val hw = r.codecs.filter { mime in it.mimes && it.isHardware && !it.isAlias }
            if (hw.isEmpty()) continue
            val usable = DecoderSelector.selectAll(r.codecs, mime, r.panelW, r.panelH)
            val ref = usable.firstOrNull() ?: hw.first()
            var flags = 0
            if (usable.isNotEmpty()) flags = flags or CAP_NATIVE60
            if (hw.any { it.lowLatencyFeature }) flags = flags or CAP_LOW_LATENCY
            codecs += "{\"fourcc\":${str(fourcc)},\"max_w\":${ref.maxW},\"max_h\":${ref.maxH},\"flags\":$flags}"
        }

        val sb = StringBuilder()
        sb.append("{\"proto\":1")
        sb.append(",\"android_api\":").append(r.androidApi)
        sb.append(",\"panel_w\":").append(r.panelW)
        sb.append(",\"panel_h\":").append(r.panelH)
        sb.append(",\"panel_ppi_x10\":").append(r.panelPpiX10)
        sb.append(",\"refresh_x100\":[").append(refresh.joinToString(",")).append(']')
        sb.append(",\"codecs\":[").append(codecs.take(MAX_CODECS).joinToString(",")).append(']')
        sb.append(",\"decoder\":").append(str(r.selected.getOrNull(0)?.name ?: ""))
        sb.append(",\"decoder_fallback\":").append(str(r.selected.getOrNull(1)?.name ?: ""))
        sb.append('}')
        return sb.toString()
    }

    private fun str(s: String): String {
        val sb = StringBuilder("\"")
        for (c in s) when {
            c == '"' -> sb.append("\\\"")
            c == '\\' -> sb.append("\\\\")
            c < ' ' -> sb.append(String.format("\\u%04x", c.code))
            else -> sb.append(c)
        }
        return sb.append('"').toString()
    }
}
