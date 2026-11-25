package dev.mayamirror.client

import android.view.Surface

/** JNI entry points of libmayaclient (see jni_bridge.cpp). All calls come from the main thread. */
object NativeBridge {
    init {
        System.loadLibrary("mayaclient")
    }

    external fun start(capsJson: String): Boolean
    external fun stop()
    external fun surfaceCreated(surface: Surface)
    external fun surfaceDestroyed()
    external fun setOverlay(enabled: Boolean)
    /** Panel mode in effect, shown as mode=WxH@Hz in the STATS line. */
    external fun setDisplayMode(w: Int, h: Int, hz: Int)
    external fun lastStatsLine(): String
}
