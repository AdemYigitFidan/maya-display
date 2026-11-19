package dev.mayamirror.probe

import java.io.File

/** Access units as (offset, length) ranges into one backing array. */
class Stream(val data: ByteArray, val offs: IntArray, val lens: IntArray) {
    val count get() = offs.size
}

object Parser {
    fun load(f: File, mime: String): Stream {
        val d = f.readBytes()
        return when (mime) {
            "video/av01" -> ivf(d)
            "video/hevc" -> annexB(d, true)
            "video/avc" -> annexB(d, false)
            else -> throw IllegalArgumentException("mime $mime")
        }
    }

    private fun ivf(d: ByteArray): Stream {
        val o = ArrayList<Int>(); val l = ArrayList<Int>()
        var p = 32
        while (p + 12 <= d.size) {
            val sz = (d[p].toInt() and 0xff) or ((d[p + 1].toInt() and 0xff) shl 8) or
                ((d[p + 2].toInt() and 0xff) shl 16) or ((d[p + 3].toInt() and 0xff) shl 24)
            p += 12
            if (sz < 0 || p + sz > d.size) break
            o.add(p); l.add(sz); p += sz
        }
        return Stream(d, o.toIntArray(), l.toIntArray())
    }

    private fun annexB(d: ByteArray, hevc: Boolean): Stream {
        // NAL starts: index of the 00 00 01 triple (a preceding 00 is included as 4-byte start code)
        val starts = ArrayList<Int>() // start-code begin
        val payload = ArrayList<Int>()
        var i = 0
        while (i + 3 <= d.size) {
            if (d[i].toInt() == 0 && d[i + 1].toInt() == 0 && d[i + 2].toInt() == 1) {
                val sc = if (i > 0 && d[i - 1].toInt() == 0) i - 1 else i
                starts.add(sc); payload.add(i + 3)
                i += 3
            } else i++
        }
        val o = ArrayList<Int>(); val l = ArrayList<Int>()
        var auStart = if (starts.isEmpty()) 0 else starts[0]
        var prefixStart = -1
        var haveVcl = false
        for (k in starts.indices) {
            val p = payload[k]
            if (p >= d.size) break
            val b0 = d[p].toInt() and 0xff
            val type: Int
            val isVcl: Boolean
            val firstSlice: Boolean
            val isSuffix: Boolean
            if (hevc) {
                type = (b0 shr 1) and 0x3f
                isVcl = type <= 31
                firstSlice = isVcl && p + 2 < d.size && (d[p + 2].toInt() and 0x80) != 0
                isSuffix = type == 40 || type == 38 || type == 37 || type == 36 // suffix SEI, FD, EOB, EOS
            } else {
                type = b0 and 0x1f
                isVcl = type == 1 || type == 5
                firstSlice = isVcl && p + 1 < d.size && (d[p + 1].toInt() and 0x80) != 0
                isSuffix = type == 10 || type == 11 || type == 12
            }
            if (isVcl) {
                if (firstSlice) {
                    if (haveVcl) {
                        val cut = if (prefixStart >= 0) prefixStart else starts[k]
                        o.add(auStart); l.add(cut - auStart)
                        auStart = cut
                    }
                    haveVcl = true
                }
                prefixStart = -1
            } else if (!isSuffix) {
                if (prefixStart < 0) prefixStart = starts[k]
            }
        }
        if (haveVcl) { o.add(auStart); l.add(d.size - auStart) }
        return Stream(d, o.toIntArray(), l.toIntArray())
    }
}
