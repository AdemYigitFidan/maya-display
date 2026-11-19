package dev.mayamirror.bench

import android.app.Activity
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.Process
import android.util.Log
import android.view.Gravity
import android.view.WindowManager
import android.widget.TextView
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.atomic.AtomicLong

private const val TAG = "MAYABENCH"
private const val ACTION_PERM = "dev.mayamirror.bench.USB_PERMISSION"
private const val ACK_MAGIC = 0x4B434100
private const val LAST_FLAG = 1 shl 27

class BenchActivity : Activity() {
    private val msgs = AtomicLong()
    private val bytes = AtomicLong()
    private val acks = AtomicLong()
    private val errors = AtomicLong()
    @Volatile private var mode = "idle"
    @Volatile private var connected = false
    @Volatile private var lastError = "-"
    @Volatile private var generation = 0

    private lateinit var tv: TextView
    private val ui = Handler(Looper.getMainLooper())
    private var accessoryPfd: ParcelFileDescriptor? = null
    private var sockets = ArrayList<Socket>()
    private var receiverRegistered = false

    private val ticker = object : Runnable {
        override fun run() {
            val m = msgs.get(); val b = bytes.get(); val a = acks.get(); val e = errors.get()
            Log.i(TAG, "mode=$mode connected=$connected msgs=$m bytes=$b acks=$a errors=$e last=$lastError")
            tv.text = "mode: $mode\nconnected: $connected\nmessages: $m\nMB received: %.2f\nACKs sent: $a\nerrors: $e\nlast error: $lastError".format(b / 1048576.0)
            ui.postDelayed(this, 1000)
        }
    }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            when (i.action) {
                ACTION_PERM -> {
                    val acc = accessoryExtra(i)
                    if (i.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false) && acc != null) openAcc(acc)
                    else fail("USB permission denied")
                }
                UsbManager.ACTION_USB_ACCESSORY_DETACHED -> {
                    Log.i(TAG, "accessory detached")
                    closeAll()
                    connected = false
                }
            }
        }
    }

    override fun onCreate(s: Bundle?) {
        super.onCreate(s)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setShowWhenLocked(true); setTurnScreenOn(true)
        tv = TextView(this).apply {
            textSize = 40f; setTextColor(Color.WHITE); setBackgroundColor(Color.BLACK)
            gravity = Gravity.CENTER_VERTICAL; setPadding(48, 24, 48, 24)
        }
        setContentView(tv)
        val f = IntentFilter().apply {
            addAction(ACTION_PERM); addAction(UsbManager.ACTION_USB_ACCESSORY_DETACHED)
        }
        registerReceiver(receiver, f, Context.RECEIVER_NOT_EXPORTED)
        receiverRegistered = true
        ui.post(ticker)
        handle(intent)
    }

    override fun onNewIntent(i: Intent) {
        super.onNewIntent(i)
        handle(i)
    }

    override fun onDestroy() {
        ui.removeCallbacks(ticker)
        if (receiverRegistered) unregisterReceiver(receiver)
        closeAll()
        super.onDestroy()
    }

    private fun accessoryExtra(i: Intent): UsbAccessory? =
        i.getParcelableExtra(UsbManager.EXTRA_ACCESSORY, UsbAccessory::class.java)

    private fun handle(i: Intent) {
        val req = i.getStringExtra("mode")
        val isAcc = i.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED
        when {
            req == "adb" -> startAdb()
            req == "aoa" || isAcc -> startAoa(i)
            else -> Log.i(TAG, "no mode given (idle)")
        }
    }

    private fun resetCounters() {
        msgs.set(0); bytes.set(0); acks.set(0); errors.set(0); lastError = "-"; connected = false
    }

    private fun fail(msg: String) {
        errors.incrementAndGet(); lastError = msg; Log.e(TAG, msg)
    }

    private fun closeAll() {
        generation++
        for (s in sockets) try { s.close() } catch (_: Exception) {}
        sockets = ArrayList()
        try { accessoryPfd?.close() } catch (_: Exception) {}
        accessoryPfd = null
    }

    // ---------------- adb mode ----------------
    private fun startAdb() {
        closeAll(); resetCounters(); mode = "adb"
        val gen = generation
        Thread({
            val video = connectRetry(27183, gen) ?: return@Thread
            val ctrl = connectRetry(27184, gen) ?: return@Thread
            synchronized(this) { sockets.add(video); sockets.add(ctrl) }
            val out = ctrl.getOutputStream()
            val ackBuf = ByteArray(16)
            val lock = Any()
            connected = true
            Log.i(TAG, "READY adb")
            val vt = Thread({ readLoop(video.getInputStream(), out, ackBuf, lock, gen) }, "bench-video")
            val ct = Thread({ readLoop(ctrl.getInputStream(), out, ackBuf, lock, gen) }, "bench-ctrl")
            vt.start(); ct.start()
        }, "bench-connect").start()
    }

    private fun connectRetry(port: Int, gen: Int): Socket? {
        while (gen == generation) {
            val s = Socket()
            try {
                s.tcpNoDelay = true
                s.connect(InetSocketAddress("127.0.0.1", port), 1000)
                // adb reverse accepts instantly even without a host listener; a dead
                // tunnel shows up as an immediate EOF, handled by the reader as an error.
                return s
            } catch (e: Exception) {
                try { s.close() } catch (_: Exception) {}
                lastError = "connect $port: ${e.message}"
                try { Thread.sleep(200) } catch (_: InterruptedException) {}
            }
        }
        return null
    }

    // ---------------- AOA mode ----------------
    private fun startAoa(i: Intent) {
        val um = getSystemService(Context.USB_SERVICE) as UsbManager
        val acc = accessoryExtra(i) ?: um.accessoryList?.firstOrNull()
        if (acc == null) { mode = "aoa"; fail("no accessory attached"); return }
        closeAll(); resetCounters(); mode = "aoa"
        if (um.hasPermission(acc)) openAcc(acc)
        else {
            val pi = PendingIntent.getBroadcast(
                this, 0, Intent(ACTION_PERM).setPackage(packageName),
                PendingIntent.FLAG_MUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
            um.requestPermission(acc, pi)
            Log.i(TAG, "requested USB permission")
        }
    }

    private fun openAcc(acc: UsbAccessory) {
        val um = getSystemService(Context.USB_SERVICE) as UsbManager
        if (accessoryPfd != null) return
        val pfd = um.openAccessory(acc)
        if (pfd == null) { fail("openAccessory returned null"); return }
        accessoryPfd = pfd
        val gen = generation
        // f_accessory has message semantics: each read() consumes a whole USB request and drops what does not fit.
        // Always read through a large (>=16 KiB) buffer and reassemble frames in userspace.
        val inp = AccessoryInputStream(FileInputStream(pfd.fileDescriptor))  // exactly 16 KiB per underlying read, never available()
        val out = FileOutputStream(pfd.fileDescriptor)
        connected = true
        Log.i(TAG, "READY aoa")
        Thread({ readLoop(inp, out, ByteArray(16), Any(), gen) }, "bench-aoa").start()
    }

    // ---------------- shared parser ----------------
    private fun le32(b: ByteArray, o: Int) =
        (b[o].toInt() and 0xff) or ((b[o + 1].toInt() and 0xff) shl 8) or
            ((b[o + 2].toInt() and 0xff) shl 16) or ((b[o + 3].toInt() and 0xff) shl 24)

    /** f_accessory: one read == one USB request (BULK_BUFFER_SIZE 16 KiB); smaller loses data, larger -> EINVAL. */
    private val AOA_READ = 16384

    private fun put32(b: ByteArray, o: Int, v: Int) {
        b[o] = v.toByte(); b[o + 1] = (v ushr 8).toByte(); b[o + 2] = (v ushr 16).toByte(); b[o + 3] = (v ushr 24).toByte()
    }

    /** Fill [dst] from [off] for exactly [n] bytes (or discard when [dst] is the scratch buffer). */
    private fun readFully(inp: InputStream, dst: ByteArray, off: Int, n: Int): Boolean {
        var got = 0
        while (got < n) {
            val r = inp.read(dst, off + got, n - got)
            if (r < 0) return false
            got += r
        }
        return true
    }

    /**
     * Reads frames forever. [ackBuf] and [lock] are shared by all readers writing to [out]
     * (adb mode: both channels' ACKs go to the control socket).
     */
    private fun readLoop(inp: InputStream, out: OutputStream, ackBuf: ByteArray, lock: Any, gen: Int) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        val hdr = ByteArray(16)
        val buf = ByteArray(1 shl 20)
        try {
            while (gen == generation) {
                if (!readFully(inp, hdr, 0, 16)) { if (gen == generation) fail("EOF"); break }
                val len = le32(hdr, 0)
                val id = le32(hdr, 4)
                if (len < 0) { fail("bad len $len"); break }
                var left = len
                while (left > 0) {
                    val r = inp.read(buf, 0, if (left < AOA_READ) left else AOA_READ)  // never pass >16 KiB to f_accessory (EINVAL)
                    if (r < 0) { fail("EOF in payload"); return }
                    left -= r
                }
                bytes.addAndGet(16L + len)
                val ch = id ushr 28
                if (ch == 0 && (id and LAST_FLAG) == 0) continue // intermediate video chunk
                msgs.incrementAndGet()
                synchronized(lock) {
                    put32(ackBuf, 0, ACK_MAGIC or ch)
                    put32(ackBuf, 4, id)
                    System.arraycopy(hdr, 8, ackBuf, 8, 8)
                    out.write(ackBuf, 0, 16)
                    out.flush()
                }
                acks.incrementAndGet()
            }
        } catch (e: Exception) {
            if (gen == generation) fail("${e.javaClass.simpleName}: ${e.message}")
        }
    }
}

/**
 * f_accessory has message semantics: each read() returns one USB request (<= 16 KiB) and drops what does not
 * fit the caller's buffer; FIONREAD (available()) is unsupported (EINVAL). This wrapper always reads exactly
 * 16 KiB from the fd into its own buffer and serves callers from it. It never calls available().
 */
class AccessoryInputStream(private val src: java.io.InputStream) : java.io.InputStream() {
    private val buf = ByteArray(16384)
    private var pos = 0
    private var lim = 0
    private fun fill(): Boolean {
        val n = src.read(buf, 0, buf.size)
        if (n < 0) return false
        pos = 0; lim = n
        return true
    }
    override fun read(): Int {
        while (pos >= lim) if (!fill()) return -1
        return buf[pos++].toInt() and 0xff
    }
    override fun read(b: ByteArray, off: Int, len: Int): Int {
        if (len == 0) return 0
        while (pos >= lim) if (!fill()) return -1
        val n = minOf(len, lim - pos)
        System.arraycopy(buf, pos, b, off, n)
        pos += n
        return n
    }
    override fun available(): Int = lim - pos
    override fun close() = src.close()
}
