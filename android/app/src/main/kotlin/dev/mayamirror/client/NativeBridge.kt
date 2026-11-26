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

    // Instrumented-test hooks: product decoder path into an offscreen reader, no network/EGL.
    external fun selfTestBegin(w: Int, h: Int): Boolean
    /** Copies one AU into a pool slot and queues it; blocks up to 5 s when the pool/queue is full. */
    external fun selfTestPush(buf: ByteArray, off: Int, len: Int, keyframe: Boolean, seq: Int): Boolean
    /** Injects a decoder error as the async error callback would (flush path; recreate when fatal). */
    external fun selfTestInjectError(fatal: Boolean)
    /** [decoded, errors, recoveries, dropped] */
    external fun selfTestResult(): IntArray
    external fun selfTestEnd()
}
