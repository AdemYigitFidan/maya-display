package dev.mayamirror.client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class DecoderSelectorTest {
    private fun codec(
        name: String, mime: String = "video/hevc", hw: Boolean = true, alias: Boolean = false,
        ll: Boolean = false, ok: Boolean = true,
    ) = CodecInfo(name, setOf(mime), hw, alias, ll, { m, _, _, _ -> ok && m == mime }, 4096, 2176)

    private val g6 = listOf(
        codec("c2.mtk.hevc.decoder"),
        codec("c2.mtk.hevc.decoder.lowlatency", ll = true),
        codec("c2.android.hevc.decoder", hw = false),
        codec("c2.mtk.av1.decoder", mime = "video/av01"),
    )

    @Test fun `prefers lowlatency component`() {
        val names = DecoderSelector.selectAll(g6, "video/hevc", 2944, 1840).map { it.name }
        assertEquals(listOf("c2.mtk.hevc.decoder.lowlatency", "c2.mtk.hevc.decoder"), names)
    }

    @Test fun `excludes software c2 android hevc decoder`() {
        val names = DecoderSelector.selectAll(g6, "video/hevc", 2944, 1840).map { it.name }
        assertEquals(false, "c2.android.hevc.decoder" in names)
    }

    @Test fun `excludes aliases`() {
        val caps = g6 + codec("OMX.alias.hevc", alias = true, ll = true)
        assertEquals(false, DecoderSelector.selectAll(caps, "video/hevc", 2944, 1840).any { it.isAlias })
    }

    @Test fun `returns null when size or rate unsupported`() {
        assertNull(DecoderSelector.select(listOf(codec("c2.mtk.hevc.decoder", ok = false)), "video/hevc", 2944, 1840))
    }

    @Test fun `filters by mime`() {
        val only = listOf(codec("c2.mtk.hevc.decoder.lowlatency", ll = true))
        assertNull(DecoderSelector.select(only, "video/av01", 2944, 1840))
    }

    @Test fun `falls back to plain component when lowlatency absent`() {
        val r = DecoderSelector.select(listOf(codec("c2.mtk.hevc.decoder")), "video/hevc", 2944, 1840)
        assertEquals("c2.mtk.hevc.decoder", r?.name)
    }
}
