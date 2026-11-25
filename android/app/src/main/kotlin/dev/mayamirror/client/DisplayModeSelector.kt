package dev.mayamirror.client

import kotlin.math.abs

data class ModeInfo(val id: Int, val w: Int, val h: Int, val refreshHz: Float)

/** Picks the panel mode: 120 Hz at panel resolution, else 60 Hz; never 144 (K-18). */
object DisplayModeSelector {
    private const val TOLERANCE_HZ = 0.5f

    fun select(modes: List<ModeInfo>, panelW: Int, panelH: Int): ModeInfo? {
        val sameRes = modes.filter {
            (it.w == panelW && it.h == panelH) || (it.w == panelH && it.h == panelW)
        }
        for (target in floatArrayOf(120f, 60f)) {
            val hit = sameRes.filter { abs(it.refreshHz - target) <= TOLERANCE_HZ }.minByOrNull { it.id }
            if (hit != null) return hit
        }
        return null
    }
}
