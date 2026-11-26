package dev.mayamirror.client

/** Splits an Annex-B HEVC stream into access units (port of the S03 probe parser). */
object AnnexBSplitter {
    /** Returns one byte range per AU: [start, endExclusive-1]. */
    fun split(d: ByteArray): List<IntRange> {
        val starts = ArrayList<Int>()
        val payload = ArrayList<Int>()
        var i = 0
        while (i + 3 <= d.size) {
            if (d[i].toInt() == 0 && d[i + 1].toInt() == 0 && d[i + 2].toInt() == 1) {
                starts.add(if (i > 0 && d[i - 1].toInt() == 0) i - 1 else i)
                payload.add(i + 3)
                i += 3
            } else i++
        }
        val out = ArrayList<IntRange>()
        var auStart = if (starts.isEmpty()) 0 else starts[0]
        var prefixStart = -1
        var haveVcl = false
        for (k in starts.indices) {
            val p = payload[k]
            if (p >= d.size) break
            val type = (d[p].toInt() and 0xff shr 1) and 0x3f
            val isVcl = type <= 31
            val firstSlice = isVcl && p + 2 < d.size && (d[p + 2].toInt() and 0x80) != 0
            // End of sequence/bitstream, filler data and suffix SEI belong to the current AU.
            val isSuffix = type == 40 || type == 38 || type == 37 || type == 36
            if (isVcl) {
                if (firstSlice) {
                    if (haveVcl) {
                        val cut = if (prefixStart >= 0) prefixStart else starts[k]
                        out.add(auStart until cut)
                        auStart = cut
                    }
                    haveVcl = true
                }
                prefixStart = -1
            } else if (!isSuffix) {
                if (prefixStart < 0) prefixStart = starts[k]
            }
        }
        if (haveVcl) out.add(auStart until d.size)
        return out
    }

    /** True when the AU contains an IRAP VCL NAL (types 16..21), i.e. VIDEO_AU keyframe. */
    fun isKeyframe(d: ByteArray, au: IntRange): Boolean {
        var i = au.first
        while (i + 3 < au.last + 1) {
            if (d[i].toInt() == 0 && d[i + 1].toInt() == 0 && d[i + 2].toInt() == 1) {
                val type = (d[i + 3].toInt() and 0xff shr 1) and 0x3f
                if (type in 16..21) return true
                i += 3
            } else i++
        }
        return false
    }
}
