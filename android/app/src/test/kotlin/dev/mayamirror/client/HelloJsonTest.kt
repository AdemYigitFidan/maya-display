package dev.mayamirror.client

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Test

class HelloJsonTest {
    private fun codec(name: String, mime: String, ll: Boolean, hw: Boolean = true) =
        CodecInfo(name, setOf(mime), hw, false, ll, { m, _, _, _ -> m == mime }, 4096, 2176)

    private val hevcLl = codec("c2.mtk.hevc.decoder.lowlatency", "video/hevc", true)
    private val hevc = codec("c2.mtk.hevc.decoder", "video/hevc", false)
    private val modes = listOf(
        ModeInfo(1, 2944, 1840, 144f), ModeInfo(2, 2944, 1840, 120f),
        ModeInfo(3, 2944, 1840, 60f), ModeInfo(4, 2944, 1840, 30f),
    )

    private fun report(codecs: List<CodecInfo>, modes: List<ModeInfo> = this.modes) = CapsReport(
        36, 2944, 1840, 2730, modes, codecs, listOf(hevcLl, hevc),
    )

    private val all = listOf(
        hevc, hevcLl,
        codec("c2.mtk.av1.decoder", "video/av01", false), codec("c2.mtk.av1.decoder.lowlatency", "video/av01", true),
        codec("c2.mtk.avc.decoder", "video/avc", false), codec("c2.mtk.avc.decoder.lowlatency", "video/avc", true),
        codec("c2.android.hevc.decoder", "video/hevc", false, hw = false),
    )

    @Test fun `build matches golden`() {
        val golden = this::class.java.getResource("/hello_caps_golden.json")!!.readText()
        val a = JSONObject(HelloJson.build(report(all)))
        val b = JSONObject(golden)
        assertEquals(norm(b), norm(a))
    }

    private fun norm(v: Any?): Any? = when (v) {
        is JSONObject -> v.keys().asSequence().associateWith { norm(v.get(it)) }
        is org.json.JSONArray -> (0 until v.length()).map { norm(v.get(it)) }
        else -> v
    }

    @Test fun `refresh list only at panel resolution`() {
        val m = modes + ModeInfo(5, 1472, 920, 90f) + ModeInfo(6, 2944, 1840, 60.001f)
        val j = JSONObject(HelloJson.build(report(all, m)))
        assertEquals("[14400,12000,6000,3000]", j.getJSONArray("refresh_x100").toString())
    }

    @Test fun `omits codec without hardware decoder`() {
        val sw = listOf(hevc, hevcLl, codec("c2.android.av1.decoder", "video/av01", false, hw = false))
        val codecs = JSONObject(HelloJson.build(report(sw))).getJSONArray("codecs")
        assertEquals(1, codecs.length())
        assertEquals("hvc1", codecs.getJSONObject(0).getString("fourcc"))
    }

    @Test fun `landscape panel normalizes portrait-reported size`() {
        assertEquals(Pair(2944, 1840), HelloJson.landscapePanel(1840, 2944))
        assertEquals(Pair(2944, 1840), HelloJson.landscapePanel(2944, 1840))
    }
}
