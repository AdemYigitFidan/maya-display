package dev.mayamirror.probe

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.LockSupport

class DecodeParams(
    val file: File, val mime: String, val cfg: Int, val frames: Int,
    val decoder: String?, val holdMs: Long = 0, val onMid: (() -> Unit)? = null,
)

object Decode {
    const val TAG = "MAYAPROBE"
    const val PERIOD_NS = 16_666_667L
    const val PTS_STEP = 16667L

    private fun waitUntil(t: Long) {
        while (true) {
            val d = t - System.nanoTime()
            if (d <= 0) return
            if (d > 300_000) LockSupport.parkNanos(d - 200_000)
        }
    }

    private fun pct(sorted: LongArray, p: Double): Long =
        if (sorted.isEmpty()) -1 else sorted[(Math.ceil(p * sorted.size).toInt() - 1).coerceIn(0, sorted.size - 1)]

    private fun stats(a: LongArray, from: Int): JSONObject {
        val v = a.drop(from).filter { it >= 0 }.sorted().toLongArray()
        return JSONObject().put("n", v.size).put("p50", pct(v, .5)).put("p95", pct(v, .95))
            .put("p99", pct(v, .99)).put("max", if (v.isEmpty()) -1 else v.last())
    }

    fun run(surface: Surface, p: DecodeParams): JSONObject {
        val res = JSONObject()
        res.put("file", p.file.name).put("mime", p.mime).put("cfg", p.cfg)
        val stream = Parser.load(p.file, p.mime)
        val n = if (p.frames > 0) minOf(p.frames, stream.count) else stream.count
        res.put("au_total_in_file", stream.count)
        val m = Regex("(\\d+)x(\\d+)").find(p.file.name)!!
        val w = m.groupValues[1].toInt(); val h = m.groupValues[2].toInt()
        val name = Caps.pickDecoder(p.mime, p.decoder)
        res.put("decoder", name)
        Log.i(TAG, "decoder=$name ${p.file.name} cfg=${p.cfg} AUs=$n")

        val tQueue = LongArray(n); val tOut = LongArray(n); val tRend = LongArray(n)
        val queued = AtomicInteger(); val outCount = AtomicInteger()
        var firstOutQueued = -1
        var maxInFlight = 0
        var firstOutNs = 0L; var lastOutNs = 0L
        val errors = JSONArray()
        val free = LinkedBlockingQueue<Int>()
        val eos = CountDownLatch(1)
        val ht = HandlerThread("codec-cb").also { it.start() }
        val handler = Handler(ht.looper)
        val applied = JSONArray()

        fun buildFormat(retryPriority: Boolean): MediaFormat {
            applied.let { while (it.length() > 0) it.remove(0) }
            val f = MediaFormat.createVideoFormat(p.mime, w, h)
            f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 4 shl 20)
            f.setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT709)
            f.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
            f.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO)
            applied.put("max-input-size=4MiB").put("bt709/limited/sdr")
            // cfg: 0 none | 1 low-latency | 2 low-latency+vdec-lowlatency+operating-rate | 3 = 2 + MTK cpu boost | 4 operating-rate only
            if (p.cfg in 1..3) { f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1); applied.put("low-latency=1") }
            if (p.cfg in 2..3) { f.setInteger("vdec-lowlatency", 1); applied.put("vdec-lowlatency=1") }
            if (p.cfg in 2..4) {
                if (!retryPriority) { f.setInteger(MediaFormat.KEY_OPERATING_RATE, Short.MAX_VALUE.toInt()); applied.put("operating-rate=32767") }
                else { f.setInteger(MediaFormat.KEY_PRIORITY, 0); applied.put("priority=0 (operating-rate rejected)") }
            }
            if (p.cfg == 3) { f.setInteger("vendor.mtk.vdec.cpu.boost.mode.value", 1); applied.put("vendor.mtk.vdec.cpu.boost.mode.value=1") }
            return f
        }

        val cb = object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, index: Int) { free.add(index) }
            override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                val now = System.nanoTime()
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0 && info.size == 0) {
                    try { c.releaseOutputBuffer(index, false) } catch (_: Throwable) {}
                    eos.countDown(); return
                }
                val i = (info.presentationTimeUs / PTS_STEP).toInt()
                if (i in 0 until n && tOut[i] == 0L) tOut[i] = now
                val oc = outCount.incrementAndGet()
                if (oc == 1) { firstOutQueued = queued.get(); firstOutNs = now }
                lastOutNs = now
                try { c.releaseOutputBuffer(index, System.nanoTime()) } catch (e: Throwable) { errors.put("release: $e") } // timed release (= now) so onFrameRendered fires
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) eos.countDown()
            }
            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                errors.put("onError: $e diag=${e.diagnosticInfo}"); Log.e(TAG, "codec error $e")
            }
            override fun onOutputFormatChanged(c: MediaCodec, f: MediaFormat) { res.put("output_format", f.toString()) }
        }

        fun create(retry: Boolean): MediaCodec {
            val c = MediaCodec.createByCodecName(name)
            c.setCallback(cb, handler)
            c.setOnFrameRenderedListener({ _, pts, ns ->
                val i = (pts / PTS_STEP).toInt()
                if (i in 0 until n) tRend[i] = ns
            }, handler)
            c.configure(buildFormat(retry), surface, null, 0)
            return c
        }

        var codec: MediaCodec
        try {
            codec = create(false)
        } catch (e: Throwable) {
            if (p.cfg < 2) throw e
            Log.w(TAG, "configure failed with operating-rate: $e; retrying with priority=0")
            res.put("configure_retry_reason", e.toString())
            codec = create(true)
        }
        res.put("config_keys_applied", applied)
        if (p.cfg >= 1) {
            res.put("FEATURE_LowLatency_supported", Caps.decoders(p.mime).first { it.name == name }
                .getCapabilitiesForType(p.mime).isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency))
        }
        codec.start()
        // wait until the codec can take input, so the first tick is not a stall
        val w0 = System.nanoTime()
        while (free.isEmpty() && System.nanoTime() - w0 < 3_000_000_000L) Thread.sleep(1)

        var stalls = 0
        val t0 = System.nanoTime() + 5_000_000
        var completed = 0
        for (i in 0 until n) {
            waitUntil(t0 + i * PERIOD_NS)
            if (i == n / 2) p.onMid?.invoke()
            var idx = free.poll()
            if (idx == null) {
                stalls++
                idx = free.poll(2, TimeUnit.SECONDS)
                if (idx == null) { errors.put("no input buffer for AU $i"); break }
            }
            try {
                val buf = codec.getInputBuffer(idx)!!
                buf.clear()
                if (stream.lens[i] > buf.capacity()) { errors.put("AU $i too big ${stream.lens[i]}"); break }
                buf.put(stream.data, stream.offs[i], stream.lens[i])
                val flags = if (i == 0) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
                val q = queued.incrementAndGet()
                val infl = q - outCount.get()
                if (infl > maxInFlight) maxInFlight = infl
                tQueue[i] = System.nanoTime()
                codec.queueInputBuffer(idx, 0, stream.lens[i], i * PTS_STEP, flags)
                completed++
            } catch (e: Throwable) { errors.put("queue AU $i: $e"); break }
        }
        try {
            val idx = free.poll(2, TimeUnit.SECONDS)
            if (idx != null) codec.queueInputBuffer(idx, 0, 0, n * PTS_STEP, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
        } catch (e: Throwable) { errors.put("eos: $e") }
        val eosOk = eos.await(3, TimeUnit.SECONDS)
        Thread.sleep(100) // let onFrameRendered callbacks land
        if (p.holdMs > 0) Thread.sleep(p.holdMs)
        try { codec.stop() } catch (_: Throwable) {}
        codec.release(); ht.quitSafely()

        val dec = LongArray(n) { if (tOut[it] != 0L) (tOut[it] - tQueue[it]) / 1000 else -1 }
        val rend = LongArray(n) { if (tRend[it] != 0L) (tRend[it] - tQueue[it]) / 1000 else -1 }
        val outN = outCount.get()
        res.put("frames_queued", completed).put("frames_out", outN).put("frames_missing", completed - outN)
            .put("eos_seen", eosOk).put("errors", errors).put("input_stalls", stalls)
            .put("held_before_first_output", if (firstOutQueued < 0) -1 else firstOutQueued - 1)
            .put("max_in_flight", maxInFlight)
            .put("rendered_callbacks", tRend.count { it != 0L })
            .put("out_fps", if (outN > 1 && lastOutNs > firstOutNs) (outN - 1) * 1e9 / (lastOutNs - firstOutNs) else 0.0)
        res.put("decode_us", stats(dec, 5)).put("render_us", stats(rend, 5))
        res.put("first5_decode_us", JSONArray(dec.take(5))).put("first5_render_us", JSONArray(rend.take(5)))
        res.put("decode_us_per_frame", JSONArray(dec)).put("render_us_per_frame", JSONArray(rend))
        return res
    }
}
