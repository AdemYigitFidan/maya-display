package dev.mayamirror.probe

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.util.Log
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.Surface
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class ProbeActivity : Activity() {
    private val tag = "MAYAPROBE"
    private lateinit var sv: SurfaceView
    private val surfaceReady = CountDownLatch(1)
    private var started = false

    @Suppress("DEPRECATION")
    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.also {
            it.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        window.setDecorFitsSystemWindows(false)
        sv = SurfaceView(this)
        sv.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(h: SurfaceHolder) {}
            override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, hh: Int) {
                Log.i(tag, "surfaceChanged ${w}x$hh")
                surfaceReady.countDown()
            }
            override fun surfaceDestroyed(h: SurfaceHolder) {}
        })
        val file = intent.getStringExtra("file")
        val cmd = intent.getStringExtra("cmd") ?: "caps"
        if (file != null && (cmd == "decode" || cmd == "show" || cmd == "modes")) {
            Regex("(\\d+)x(\\d+)").find(file)?.let { sv.holder.setFixedSize(it.groupValues[1].toInt(), it.groupValues[2].toInt()) }
        }
        setContentView(sv)
        hideBars()
    }

    private fun hideBars() {
        window.insetsController?.let {
            it.hide(WindowInsets.Type.systemBars())
            it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideBars()
    }

    override fun onStart() {
        super.onStart()
        if (started) return
        started = true
        val it0 = intent
        Thread({ runCmd(it0) }, "probe-main").start()
    }

    private fun out(name: String, j: JSONObject) {
        File(getExternalFilesDir(null), name).writeText(j.toString(1))
        Log.i(tag, "RESULT $name")
    }

    private fun runCmd(i: Intent) {
        val cmd = i.getStringExtra("cmd") ?: "caps"
        try {
            when (cmd) {
                "caps" -> {
                    val j = Caps.run(display)
                    out("caps.json", j)
                    Log.i(tag, "caps ok mimes=" + j.getJSONObject("mimes").keys().asSequence().joinToString())
                }
                "decode" -> doDecode(i)
                "show" -> doShow(i)
                "modes" -> doModes(i)
                else -> Log.e(tag, "unknown cmd $cmd")
            }
        } catch (e: Throwable) {
            Log.e(tag, "FAIL $cmd: $e", e)
            try { out("error_$cmd.json", JSONObject().put("cmd", cmd).put("error", e.toString())) } catch (_: Throwable) {}
        }
        Log.i(tag, "DONE $cmd")
    }

    private fun waitSurface(): Surface {
        if (!surfaceReady.await(10, TimeUnit.SECONDS)) throw IllegalStateException("surface not ready")
        return sv.holder.surface
    }

    private fun tag(decoder: String?) = if (decoder != null && decoder.contains("lowlatency")) "ll" else "plain"

    private fun doDecode(i: Intent) {
        val file = i.getStringExtra("file")!!
        val mime = i.getStringExtra("mime")!!
        val cfg = i.getIntExtra("cfg", 0)
        val frames = i.getIntExtra("frames", -1)
        val dec = i.getStringExtra("decoder")
        val s = waitSurface()
        val r = Decode.run(s, DecodeParams(File(getExternalFilesDir(null), file), mime, cfg, frames, dec))
        out("decode_${file}_c${cfg}_${tag(r.getString("decoder"))}.json", r)
        summary(r)
    }

    private fun summary(r: JSONObject) {
        val d = r.getJSONObject("decode_us"); val rd = r.getJSONObject("render_us")
        Log.i(tag, "SUMMARY ${r.getString("file")} ${r.getString("decoder")} cfg=${r.getInt("cfg")} " +
            "out=${r.getInt("frames_out")}/${r.getInt("frames_queued")} dec_p50=${d.getLong("p50")}us p95=${d.getLong("p95")}us " +
            "rend_p50=${rd.getLong("p50")}us held=${r.getInt("held_before_first_output")} " +
            "inflight=${r.getInt("max_in_flight")} stalls=${r.getInt("input_stalls")} fps=${"%.2f".format(r.getDouble("out_fps"))} " +
            "errors=${r.getJSONArray("errors").length()}")
    }

    private fun doShow(i: Intent) {
        val file = i.getStringExtra("file")!!
        val mime = i.getStringExtra("mime") ?: mimeOf(file)
        val hold = i.getIntExtra("hold_s", 8)
        val s = waitSurface()
        val r = Decode.run(s, DecodeParams(File(getExternalFilesDir(null), file), mime, 2,
            i.getIntExtra("frames", -1), i.getStringExtra("decoder"), holdMs = hold * 1000L))
        out("show_$file.json", r)
        summary(r)
    }

    private fun mimeOf(f: String) = when {
        f.endsWith(".ivf") -> "video/av01"
        f.endsWith(".h264") -> "video/avc"
        else -> "video/hevc"
    }

    private fun mode() = Caps.modeJson(display.mode)

    private fun doModes(i: Intent) {
        val j = JSONObject()
        j.put("display", Caps.displayJson(display))
        val file = i.getStringExtra("file")
        val dec = i.getStringExtra("decoder")
        val s = waitSurface()
        val cur = display.mode
        val phases = JSONObject()
        fun phase(name: String) {
            val p = JSONObject()
            p.put("before", mode())
            if (file != null) {
                val mid = JSONArray()
                val r = Decode.run(s, DecodeParams(File(getExternalFilesDir(null), file), mimeOf(file), 2, 240, dec,
                    holdMs = 300, onMid = { mid.put(mode()) }))
                p.put("during", mid)
                p.put("decode_summary", JSONObject().put("decoder", r.get("decoder")).put("frames_out", r.get("frames_out"))
                    .put("out_fps", r.get("out_fps")).put("decode_us", r.get("decode_us")))
            } else Thread.sleep(2000)
            Thread.sleep(500)
            p.put("after", mode())
            phases.put(name, p)
            Log.i(tag, "modes $name: ${p.getJSONObject("after")}")
        }
        // (a) frame-rate hint only
        s.setFrameRate(60f, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
        phase("a_setFrameRate60")
        // (b) preferred ~120 Hz mode at panel resolution
        val sameRes = display.supportedModes.filter { it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight }
        j.put("available_rates_at_panel_res", JSONArray(sameRes.map { it.refreshRate.toDouble() }))
        val m120 = sameRes.minByOrNull { Math.abs(it.refreshRate - 120f) }
        if (m120 != null) {
            setPreferred(m120.modeId)
            s.setFrameRate(60f, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            j.put("preferred_b", Caps.modeJson(m120))
            phase("b_preferred120")
        }
        // (c) prefer 60 Hz
        val m60 = sameRes.minByOrNull { Math.abs(it.refreshRate - 60f) }
        if (m60 != null) {
            setPreferred(m60.modeId)
            j.put("preferred_c", Caps.modeJson(m60))
            phase("c_preferred60")
        }
        j.put("phases", phases)
        out("modes.json", j)
    }

    private fun setPreferred(id: Int) {
        val l = CountDownLatch(1)
        runOnUiThread {
            val lp = window.attributes
            lp.preferredDisplayModeId = id
            window.attributes = lp
            l.countDown()
        }
        l.await(2, TimeUnit.SECONDS)
        Thread.sleep(1000)
    }
}
