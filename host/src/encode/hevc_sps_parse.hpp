#pragma once
#include <cstdint>
#include <span>

#include "result.hpp"

namespace maya {

struct HevcSps {
    uint8_t nal_unit_type = 0, profile_idc = 0, tier_flag = 0, level_idc = 0, chroma_format_idc = 0,
            log2_max_poc_lsb = 0;
    uint32_t pic_width = 0, pic_height = 0;
    bool conformance_window_flag = false;
    uint32_t conf_left = 0, conf_right = 0, conf_top = 0, conf_bottom = 0;
    uint32_t bit_depth_luma = 0, bit_depth_chroma = 0;
    uint8_t max_dec_pic_buffering_minus1 = 0, max_num_reorder_pics = 0,
            max_latency_increase_plus1 = 0; // sub-layer [0]
    bool amp = false, sao = false, pcm = false, strong_intra = false, temporal_mvp = false,
         vui_present = false;
    bool video_signal_type_present = false, video_full_range_flag = false,
         colour_description_present = false;
    uint8_t video_format = 0, colour_primaries = 0, transfer_characteristics = 0,
            matrix_coefficients = 0;
};

// Parses an SPS NAL (with or without a 3/4-byte start code; EPB is removed). VUI is read only
// up to colour_description; anything after it is left unparsed.
Result<HevcSps> parse_hevc_sps(std::span<const uint8_t> nal);

} // namespace maya
