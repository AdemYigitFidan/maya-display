package dev.mayamirror.client

/** One decoder component as reported by MediaCodecList, reduced to what selection needs. */
data class CodecInfo(
    val name: String,
    val mimes: Set<String>,
    val isHardware: Boolean,
    val isAlias: Boolean,
    val lowLatencyFeature: Boolean,
    val supports: (mime: String, w: Int, h: Int, fps: Double) -> Boolean,
    val maxW: Int = 0,
    val maxH: Int = 0,
)

/** Picks hardware, non-alias decoders that can do w x h @ 60; low-latency component first, then by name. */
object DecoderSelector {
    fun selectAll(caps: List<CodecInfo>, mime: String, w: Int, h: Int): List<CodecInfo> =
        caps.filter { mime in it.mimes && it.isHardware && !it.isAlias && it.supports(mime, w, h, 60.0) }
            .sortedWith(compareBy<CodecInfo> { !it.lowLatencyFeature }.thenBy { it.name })

    fun select(caps: List<CodecInfo>, mime: String, w: Int, h: Int): CodecInfo? =
        selectAll(caps, mime, w, h).firstOrNull()
}
