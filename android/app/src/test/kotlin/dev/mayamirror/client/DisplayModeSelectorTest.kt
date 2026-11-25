package dev.mayamirror.client

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class DisplayModeSelectorTest {
    private fun m(id: Int, hz: Float, w: Int = 1840, h: Int = 2944) = ModeInfo(id, w, h, hz)

    private val g9 = listOf(m(1, 144f), m(2, 120f), m(3, 60f), m(4, 30f))

    @Test
    fun selects120WhenPresent() {
        assertEquals(2, DisplayModeSelector.select(g9, 2944, 1840)?.id)
    }

    @Test
    fun `falls back to 60 when no 120`() {
        val modes = listOf(m(1, 144f), m(3, 60f), m(4, 30f))
        assertEquals(3, DisplayModeSelector.select(modes, 2944, 1840)?.id)
    }

    @Test
    fun `never selects 144`() {
        val modes = listOf(m(1, 144f), m(4, 30f))
        assertNull(DisplayModeSelector.select(modes, 2944, 1840))
    }

    @Test
    fun `ignores other resolutions`() {
        val modes = listOf(m(1, 120f, 1920, 1200), m(2, 60f))
        assertEquals(2, DisplayModeSelector.select(modes, 2944, 1840)?.id)
        assertNull(DisplayModeSelector.select(listOf(m(1, 120f, 1920, 1200)), 2944, 1840))
    }

    @Test
    fun `matches portrait-listed modes for landscape panel`() {
        val r = DisplayModeSelector.select(listOf(m(2, 120f, 1840, 2944)), 2944, 1840)
        assertEquals(2, r?.id)
        val r2 = DisplayModeSelector.select(listOf(m(2, 120f, 2944, 1840)), 2944, 1840)
        assertEquals(2, r2?.id)
    }

    @Test
    fun `tolerates 119_88`() {
        assertEquals(7, DisplayModeSelector.select(listOf(m(7, 119.88f), m(3, 60f)), 2944, 1840)?.id)
    }

    @Test
    fun `picks lowest id among equal candidates`() {
        val modes = listOf(m(9, 120f), m(5, 120f), m(6, 119.9f))
        assertEquals(5, DisplayModeSelector.select(modes, 2944, 1840)?.id)
    }
}
