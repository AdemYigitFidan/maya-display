#include "hevc_headers.hpp"

#include <array>
#include <cerrno>

#include "bitio.hpp"

namespace maya {
namespace {

constexpr unsigned kNalIdrWRadl = 19;
constexpr unsigned kNalTrailR = 1;
constexpr unsigned kNalVps = 32;
constexpr unsigned kNalSps = 33;
constexpr unsigned kNalPps = 34;

constexpr std::size_t kScratch = 512;

constexpr uint32_t b2u(bool b) { return b ? 1u : 0u; }

void write_ptl(BitWriter &w, uint8_t level_idc) {
    w.u(2, 0);           // general_profile_space
    w.u(1, 0);           // general_tier_flag
    w.u(5, 1);           // general_profile_idc = Main
    w.u(32, 0x60000000); // compatibility flags 1 and 2
    w.u(1, 1);           // progressive_source_flag
    w.u(1, 0);           // interlaced_source_flag
    w.u(1, 0);           // non_packed_constraint_flag
    w.u(1, 1);           // frame_only_constraint_flag
    w.u(32, 0);          // 43 reserved bits + 1 flag
    w.u(12, 0);
    w.u(8, level_idc);
}

// Escapes `rbsp` and emits start code + 2-byte NAL header (temporal id 0, layer 0).
Result<std::size_t> emit_nal(unsigned nal_type, std::span<const uint8_t> rbsp,
                             std::span<uint8_t> out) {
    if (out.size() < 6)
        return Err(ENOSPC, "output buffer too small for NAL header");
    out[0] = 0;
    out[1] = 0;
    out[2] = 0;
    out[3] = 1;
    out[4] = static_cast<uint8_t>(nal_type << 1);
    out[5] = 0x01;
    const std::size_t n = add_epb(rbsp, out.subspan(6));
    if (n == kEpbOverflow)
        return Err(ENOSPC, "output buffer too small for NAL payload");
    return Ok(std::size_t{6} + n);
}

} // namespace

Result<std::size_t> write_hevc_vps(const HevcSeq &s, std::span<uint8_t> out) {
    std::array<uint8_t, kScratch> buf{};
    BitWriter w(buf);
    w.u(4, 0);       // vps_video_parameter_set_id
    w.u(1, 1);       // vps_base_layer_internal_flag
    w.u(1, 1);       // vps_base_layer_available_flag
    w.u(6, 0);       // vps_max_layers_minus1
    w.u(3, 0);       // vps_max_sub_layers_minus1
    w.u(1, 1);       // vps_temporal_id_nesting_flag
    w.u(16, 0xffff); // vps_reserved_0xffff_16bits
    write_ptl(w, s.level_idc);
    w.u(1, 1); // vps_sub_layer_ordering_info_present_flag
    w.ue(s.max_dec_pic_buffering_minus1);
    w.ue(s.max_num_reorder);
    w.ue(s.max_latency_increase_plus1);
    w.u(6, 0); // vps_max_layer_id
    w.ue(0);   // vps_num_layer_sets_minus1
    w.u(1, 0); // vps_timing_info_present_flag
    w.u(1, 0); // vps_extension_flag
    w.rbsp_trailing_bits();
    if (w.overflowed())
        return Err(ENOSPC, "VPS scratch overflow");
    return emit_nal(kNalVps, w.bytes(), out);
}

Result<std::size_t> write_hevc_sps(const HevcSeq &s, std::span<uint8_t> out) {
    std::array<uint8_t, kScratch> buf{};
    BitWriter w(buf);
    w.u(4, 0); // sps_video_parameter_set_id
    w.u(3, 0); // sps_max_sub_layers_minus1
    w.u(1, 1); // sps_temporal_id_nesting_flag
    write_ptl(w, s.level_idc);
    w.ue(0); // sps_seq_parameter_set_id
    w.ue(1); // chroma_format_idc
    w.ue(s.coded_width);
    w.ue(s.coded_height);
    const CropOffsets crop = conformance_offsets(s);
    const bool crop_on = crop.right != 0 || crop.bottom != 0;
    w.u(1, b2u(crop_on)); // conformance_window_flag
    if (crop_on) {
        w.ue(0);
        w.ue(crop.right);
        w.ue(0);
        w.ue(crop.bottom);
    }
    w.ue(0); // bit_depth_luma_minus8
    w.ue(0); // bit_depth_chroma_minus8
    w.ue(static_cast<uint32_t>(s.log2_max_poc_lsb - 4));
    w.u(1, 1); // sps_sub_layer_ordering_info_present_flag
    w.ue(s.max_dec_pic_buffering_minus1);
    w.ue(s.max_num_reorder);
    w.ue(s.max_latency_increase_plus1);
    w.ue(0);                                        // log2_min_luma_coding_block_size_minus3
    w.ue(static_cast<uint32_t>(s.ctb_log2 - 3));    // log2_diff_max_min_luma_coding_block_size
    w.ue(0);                                        // log2_min_luma_transform_block_size_minus2
    w.ue(static_cast<uint32_t>(s.tb_max_log2 - 2)); // log2_diff_max_min_luma_transform_block_size
    w.ue(s.depth_inter);
    w.ue(s.depth_intra);
    w.u(1, 0); // scaling_list_enabled_flag
    w.u(1, b2u(s.amp));
    w.u(1, b2u(s.sao));
    w.u(1, 0); // pcm_enabled_flag
    w.ue(0);   // num_short_term_ref_pic_sets
    w.u(1, 0); // long_term_ref_pics_present_flag
    w.u(1, 0); // sps_temporal_mvp_enabled_flag
    w.u(1, b2u(s.strong_intra));
    w.u(1, 1); // vui_parameters_present_flag
    w.u(1, 0); // aspect_ratio_info_present_flag
    w.u(1, 0); // overscan_info_present_flag
    w.u(1, 1); // video_signal_type_present_flag
    w.u(3, 5); // video_format = unspecified
    w.u(1, b2u(s.full_range));
    w.u(1, 1); // colour_description_present_flag
    w.u(8, s.colour_primaries);
    w.u(8, s.transfer);
    w.u(8, s.matrix);
    w.u(1, 0); // chroma_loc_info_present_flag
    w.u(1, 0); // neutral_chroma_indication_flag
    w.u(1, 0); // field_seq_flag
    w.u(1, 0); // frame_field_info_present_flag
    w.u(1, 0); // default_display_window_flag
    w.u(1, 0); // vui_timing_info_present_flag
    w.u(1, 0); // bitstream_restriction_flag
    w.u(1, 0); // sps_extension_present_flag
    w.rbsp_trailing_bits();
    if (w.overflowed())
        return Err(ENOSPC, "SPS scratch overflow");
    return emit_nal(kNalSps, w.bytes(), out);
}

Result<std::size_t> write_hevc_pps(const HevcPic &p, std::span<uint8_t> out) {
    std::array<uint8_t, kScratch> buf{};
    BitWriter w(buf);
    w.ue(0);   // pps_pic_parameter_set_id
    w.ue(0);   // pps_seq_parameter_set_id
    w.u(1, 0); // dependent_slice_segments_enabled_flag
    w.u(1, 0); // output_flag_present_flag
    w.u(3, 0); // num_extra_slice_header_bits
    w.u(1, 0); // sign_data_hiding_enabled_flag
    w.u(1, 1); // cabac_init_present_flag
    w.ue(0);   // num_ref_idx_l0_default_active_minus1
    w.ue(0);   // num_ref_idx_l1_default_active_minus1
    w.se(p.init_qp - 26);
    w.u(1, 0); // constrained_intra_pred_flag
    w.u(1, 0); // transform_skip_enabled_flag
    w.u(1, b2u(p.cu_qp_delta_enabled));
    if (p.cu_qp_delta_enabled)
        w.ue(0); // diff_cu_qp_delta_depth
    w.se(0);     // pps_cb_qp_offset
    w.se(0);     // pps_cr_qp_offset
    w.u(1, 0);   // pps_slice_chroma_qp_offsets_present_flag
    w.u(1, 0);   // weighted_pred_flag
    w.u(1, 0);   // weighted_bipred_flag
    w.u(1, 0);   // transquant_bypass_enabled_flag
    w.u(1, 0);   // tiles_enabled_flag
    w.u(1, 0);   // entropy_coding_sync_enabled_flag
    w.u(1, 1);   // pps_loop_filter_across_slices_enabled_flag
    w.u(1, 0);   // deblocking_filter_control_present_flag
    w.u(1, 0);   // pps_scaling_list_data_present_flag
    w.u(1, 0);   // lists_modification_present_flag
    w.ue(0);     // log2_parallel_merge_level_minus2
    w.u(1, 0);   // slice_segment_header_extension_present_flag
    w.u(1, 0);   // pps_extension_present_flag
    w.rbsp_trailing_bits();
    if (w.overflowed())
        return Err(ENOSPC, "PPS scratch overflow");
    return emit_nal(kNalPps, w.bytes(), out);
}

Result<std::size_t> write_hevc_slice_header(const HevcSliceHdr &h, const HevcSeq &s,
                                            std::span<uint8_t> out) {
    std::array<uint8_t, 64> buf{};
    BitWriter w(buf);
    w.u(1, 1); // first_slice_segment_in_pic_flag
    if (h.idr)
        w.u(1, 0);       // no_output_of_prior_pics_flag
    w.ue(0);             // slice_pic_parameter_set_id
    w.ue(h.idr ? 2 : 1); // slice_type: I=2, P=1
    if (!h.idr) {
        const uint32_t mask = (1u << s.log2_max_poc_lsb) - 1u;
        w.u(s.log2_max_poc_lsb, h.poc & mask); // slice_pic_order_cnt_lsb
        w.u(1, 0);                             // short_term_ref_pic_set_sps_flag
        w.ue(1);                               // num_negative_pics
        w.ue(0);                               // num_positive_pics
        w.ue(0);                               // delta_poc_s0_minus1[0]
        w.u(1, 1);                             // used_by_curr_pic_s0_flag[0]
    }
    if (s.sao) {
        w.u(1, 1); // slice_sao_luma_flag
        w.u(1, 1); // slice_sao_chroma_flag
    }
    if (!h.idr) {
        w.u(1, 0); // num_ref_idx_active_override_flag
        w.u(1, 0); // cabac_init_flag
        w.ue(0);   // five_minus_max_num_merge_cand
    }
    w.se(h.slice_qp_delta);
    w.u(1, 1);              // slice_loop_filter_across_slices_enabled_flag
    w.rbsp_trailing_bits(); // byte_alignment(): 1 then zeros
    if (w.overflowed())
        return Err(ENOSPC, "slice header scratch overflow");
    return emit_nal(h.idr ? kNalIdrWRadl : kNalTrailR, w.bytes(), out);
}

} // namespace maya
