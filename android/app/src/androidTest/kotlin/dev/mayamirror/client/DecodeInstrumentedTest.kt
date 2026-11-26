package dev.mayamirror.client

import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.Timeout
import org.junit.runner.RunWith
import java.util.concurrent.TimeUnit

@RunWith(AndroidJUnit4::class)
class DecodeInstrumentedTest {
    // Hard bound for setUp + test + tearDown: a stalled codec must fail the test, never hang the run.
    @get:Rule
    val timeout: Timeout = Timeout(90, TimeUnit.SECONDS)

    private lateinit var data: ByteArray
    private lateinit var aus: List<IntRange>

    @Before
    fun setUp() {
        val ctx = InstrumentationRegistry.getInstrumentation().context
        data = ctx.assets.open("test_1472x920.hevc").use { it.readBytes() }
        aus = AnnexBSplitter.split(data)
        assertEquals(180, aus.size)
        assertTrue("first AU must be a keyframe", AnnexBSplitter.isKeyframe(data, aus[0]))
        assertTrue(NativeBridge.selfTestBegin(1472, 920))
    }

    @After
    fun tearDown() {
        NativeBridge.selfTestEnd()
    }

    private fun push(range: IntRange, seq: Int, keyframe: Boolean, bytes: ByteArray = data, off: Int = range.first) {
        assertTrue("push seq=$seq", NativeBridge.selfTestPush(bytes, off, range.last - range.first + 1, keyframe, seq))
    }

    private fun pushAll(firstSeq: Int) {
        for ((i, au) in aus.withIndex()) push(au, firstSeq + i, AnnexBSplitter.isKeyframe(data, au))
    }

    private fun waitUntil(timeoutMs: Long, cond: (IntArray) -> Boolean): IntArray {
        val end = System.nanoTime() + timeoutMs * 1_000_000
        var r = NativeBridge.selfTestResult()
        while (!cond(r) && System.nanoTime() < end) {
            Thread.sleep(20)
            r = NativeBridge.selfTestResult()
        }
        return r
    }

    @Test
    fun decodesAllAusWithoutError() {
        pushAll(0)
        waitUntil(10_000) { it[0] >= 180 }
        Thread.sleep(300) // settle: late errors/drops must still be counted
        val r = NativeBridge.selfTestResult()
        assertEquals("decoded", 180, r[0])
        assertEquals("errors", 0, r[1])
        assertEquals("dropped", 0, r[3])
    }

    @Test
    fun recoversAfterGarbageAu() {
        for (i in 0 until 30) push(aus[i], i, AnnexBSplitter.isKeyframe(data, aus[i]))
        val g = aus[30]
        val garbage = ByteArray(g.last - g.first + 1) { 0xFF.toByte() }
        push(0..garbage.size - 1, 30, false, garbage, 0)
        for (i in 31 until aus.size) push(aus[i], i, AnnexBSplitter.isKeyframe(data, aus[i]))

        waitUntil(5_000) { it[2] >= 1 || (it[1] == 0 && it[0] >= 179) }
        Thread.sleep(300) // settle before judging and before the next round
        val r = NativeBridge.selfTestResult()
        val recovered = r[2] >= 1
        val concealed = r[1] == 0 && r[0] >= 179
        val branch = if (recovered) "recovered" else if (concealed) "concealed" else "neither"
        Log.i("MAYACLIENT", "SELFTEST garbage branch=$branch " +
            "decoded=${r[0]} errors=${r[1]} recoveries=${r[2]} dropped=${r[3]}")
        assertTrue("neither recovery nor concealment: ${r.toList()}", recovered || concealed)

        // Output continues after restarting from the IDR at the start of the clip.
        val before = NativeBridge.selfTestResult()[0]
        pushAll(1000)
        val after = waitUntil(10_000) { it[0] >= before + 150 }
        assertTrue("output stalled: before=$before after=${after[0]}", after[0] >= before + 150)
    }

    // Drives the real recovery path (c2.mtk conceals corrupt slices, so errors never occur
    // naturally): the hook sets the same flags the async error callback would.
    private fun injectAndRecover(fatal: Boolean) {
        for (i in 0 until 30) push(aus[i], i, AnnexBSplitter.isKeyframe(data, aus[i]))
        waitUntil(5_000) { it[0] >= 25 }
        val pre = NativeBridge.selfTestResult()
        NativeBridge.selfTestInjectError(fatal)
        val rec = waitUntil(5_000) { it[2] >= 1 && it[1] >= 1 }
        assertTrue("no recovery after injection: ${rec.toList()}", rec[2] >= 1)
        assertTrue("error not counted: ${rec.toList()}", rec[1] >= 1)

        // Restart from the IDR (AU 0) and keep going: output must resume.
        val before = NativeBridge.selfTestResult()[0]
        pushAll(1000)
        val after = waitUntil(10_000) { it[0] >= before + 100 }
        val kind = if (fatal) "recreate" else "flush"
        Log.i("MAYACLIENT", "SELFTEST inject kind=$kind recoveries=${after[2]} " +
            "decoded_after=${after[0] - before} errors=${after[1]} decoded_pre=${pre[0]}")
        assertTrue("output stalled after $kind: before=$before after=${after[0]}", after[0] >= before + 100)
    }

    @Test
    fun recoversAfterInjectedFlushError() = injectAndRecover(fatal = false)

    @Test
    fun recoversAfterInjectedFatalError() = injectAndRecover(fatal = true)
}
