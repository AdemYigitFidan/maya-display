#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "result.hpp"

namespace maya {

struct HevcSeq {
    uint32_t width = 0, height = 0;             // visible size
    uint32_t coded_width = 0, coded_height = 0; // coded size (align 64x16)
    // Level 5.1: 2944x1840@60 = 325 MP/s exceeds the level 5.0 limit (267 MP/s).
    uint8_t level_idc = 153;
    uint8_t ctb_log2 = 6, tb_max_log2 = 5, depth_inter = 4, depth_intra = 4;
    bool amp = true, sao = true, strong_intra = false;
    uint8_t log2_max_poc_lsb = 8;
    bool full_range = true;
    uint8_t colour_primaries = 1, transfer = 1, matrix = 1;
    uint8_t max_dec_pic_buffering_minus1 = 1, max_num_reorder = 0, max_latency_increase_plus1 = 0;
};

struct HevcPic {
    int init_qp = 26;
    bool cu_qp_delta_enabled = false;
};

struct HevcSliceHdr {
    bool idr = true;
    uint32_t poc = 0; // frames since the last IDR; the writer masks it to the LSBs
    int slice_qp_delta = 0;
};

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

struct Size {
    uint32_t w, h;
    bool operator==(const Size &) const = default;
};
// align(w,64) x align(h,16)
constexpr Size coded_size(uint32_t w, uint32_t h) { return {align_up(w, 64), align_up(h, 16)}; }

// Conformance window offsets in chroma units (4:2:0, left/top are always 0).
struct CropOffsets {
    uint32_t right, bottom;
    bool operator==(const CropOffsets &) const = default;
};
constexpr CropOffsets conformance_offsets(const HevcSeq &s) {
    return {(s.coded_width - s.width) / 2, (s.coded_height - s.height) / 2};
}

// Each writer emits start code 00 00 00 01 + 2-byte NAL header + EPB-escaped payload and
// returns the number of bytes written. Output too small => Err.
Result<std::size_t> write_hevc_vps(const HevcSeq &, std::span<uint8_t> out);
Result<std::size_t> write_hevc_sps(const HevcSeq &, std::span<uint8_t> out);
Result<std::size_t> write_hevc_pps(const HevcPic &, std::span<uint8_t> out);
// Packed slice header NAL (single slice per picture). Ends on a byte boundary, so the VA
// bit_length is the returned size * 8.
Result<std::size_t> write_hevc_slice_header(const HevcSliceHdr &, const HevcSeq &,
                                            std::span<uint8_t> out);

} // namespace maya
