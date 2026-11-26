#include "hevc_sps_parse.hpp"

#include <cerrno>
#include <vector>

#include "bitio.hpp"

namespace maya {
namespace {

// Propagates a BitReader error out of the enclosing function; assigns the value otherwise.
#define TRY_ASSIGN(var, expr)                                                                      \
    auto var##_r = (expr);                                                                         \
    if (!var##_r.ok())                                                                             \
        return var##_r.error();                                                                    \
    const auto var = var##_r.value()

struct Parser {
    BitReader r;
    explicit Parser(std::span<const uint8_t> b) : r(b) {}

    Result<void> skip(unsigned nbits) {
        while (nbits > 0) {
            const unsigned n = nbits > 32 ? 32 : nbits;
            TRY_ASSIGN(v, r.u(n));
            (void)v;
            nbits -= n;
        }
        return Ok();
    }

    Result<void> skip_ue() {
        TRY_ASSIGN(v, r.ue());
        (void)v;
        return Ok();
    }

    Result<void> profile_tier_level(uint32_t max_sub_layers_minus1, HevcSps &o) {
        TRY_ASSIGN(space, r.u(2));
        (void)space;
        TRY_ASSIGN(tier, r.u(1));
        TRY_ASSIGN(profile, r.u(5));
        o.tier_flag = static_cast<uint8_t>(tier);
        o.profile_idc = static_cast<uint8_t>(profile);
        if (auto e = skip(32 + 4 + 43 + 1); !e.ok()) // compat flags, 4 source flags, reserved
            return e;
        TRY_ASSIGN(level, r.u(8));
        o.level_idc = static_cast<uint8_t>(level);
        bool profile_present[8] = {};
        bool level_present[8] = {};
        for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
            TRY_ASSIGN(p, r.u(1));
            TRY_ASSIGN(l, r.u(1));
            profile_present[i] = p != 0;
            level_present[i] = l != 0;
        }
        if (max_sub_layers_minus1 > 0) {
            for (uint32_t i = max_sub_layers_minus1; i < 8; ++i)
                if (auto e = skip(2); !e.ok()) // reserved_zero_2bits
                    return e;
        }
        for (uint32_t i = 0; i < max_sub_layers_minus1; ++i) {
            if (profile_present[i])
                if (auto e = skip(88); !e.ok())
                    return e;
            if (level_present[i])
                if (auto e = skip(8); !e.ok())
                    return e;
        }
        return Ok();
    }

    Result<void> scaling_list_data() {
        for (unsigned size_id = 0; size_id < 4; ++size_id) {
            for (unsigned matrix_id = 0; matrix_id < 6; matrix_id += (size_id == 3 ? 3 : 1)) {
                TRY_ASSIGN(pred_mode, r.u(1));
                if (!pred_mode) {
                    if (auto e = skip_ue(); !e.ok())
                        return e;
                } else {
                    const unsigned coef_num = 1u << (4 + (size_id << 1));
                    const unsigned n = coef_num < 64 ? coef_num : 64;
                    if (size_id > 1) {
                        TRY_ASSIGN(dc, r.se());
                        (void)dc;
                    }
                    for (unsigned i = 0; i < n; ++i) {
                        TRY_ASSIGN(d, r.se());
                        (void)d;
                    }
                }
            }
        }
        return Ok();
    }

    // Fills num_delta_pocs[idx]; SPS context only (no slice-header delta_idx).
    Result<void> st_ref_pic_set(uint32_t idx, uint32_t *num_delta_pocs) {
        bool inter = false;
        if (idx != 0) {
            TRY_ASSIGN(f, r.u(1));
            inter = f != 0;
        }
        if (inter) {
            if (auto e = skip(1); !e.ok()) // delta_rps_sign
                return e;
            if (auto e = skip_ue(); !e.ok()) // abs_delta_rps_minus1
                return e;
            const uint32_t ref_n = num_delta_pocs[idx - 1];
            uint32_t count = 0;
            for (uint32_t j = 0; j <= ref_n; ++j) {
                TRY_ASSIGN(used, r.u(1));
                bool use_delta = true;
                if (!used) {
                    TRY_ASSIGN(ud, r.u(1));
                    use_delta = ud != 0;
                }
                if (used || use_delta)
                    ++count;
            }
            num_delta_pocs[idx] = count;
        } else {
            TRY_ASSIGN(neg, r.ue());
            TRY_ASSIGN(pos, r.ue());
            if (neg > 16 || pos > 16)
                return Err(EINVAL, "SPS: too many pictures in short-term RPS");
            for (uint32_t i = 0; i < neg + pos; ++i) {
                if (auto e = skip_ue(); !e.ok())
                    return e;
                if (auto e = skip(1); !e.ok())
                    return e;
            }
            num_delta_pocs[idx] = neg + pos;
        }
        return Ok();
    }
};

} // namespace

Result<HevcSps> parse_hevc_sps(std::span<const uint8_t> nal) {
    std::size_t off = 0;
    if (nal.size() >= 4 && nal[0] == 0 && nal[1] == 0 && nal[2] == 0 && nal[3] == 1)
        off = 4;
    else if (nal.size() >= 3 && nal[0] == 0 && nal[1] == 0 && nal[2] == 1)
        off = 3;
    nal = nal.subspan(off);
    if (nal.size() < 3)
        return Err(EINVAL, "SPS: NAL too short");
    if (nal[0] & 0x80)
        return Err(EINVAL, "SPS: forbidden_zero_bit set");

    HevcSps o;
    o.nal_unit_type = static_cast<uint8_t>((nal[0] >> 1) & 0x3f);
    if (o.nal_unit_type != 33)
        return Err(EINVAL, "NAL is not an SPS");

    std::vector<uint8_t> rbsp(nal.size() - 2);
    const std::size_t n = remove_epb(nal.subspan(2), rbsp);
    if (n == kEpbOverflow)
        return Err(EINVAL, "SPS: EPB removal overflow");
    rbsp.resize(n);

    Parser p(rbsp);
    BitReader &r = p.r;
    TRY_ASSIGN(vps_id, r.u(4));
    (void)vps_id;
    TRY_ASSIGN(max_sub_layers_minus1, r.u(3));
    if (max_sub_layers_minus1 > 6)
        return Err(EINVAL, "SPS: sps_max_sub_layers_minus1 out of range");
    TRY_ASSIGN(nesting, r.u(1));
    (void)nesting;
    if (auto e = p.profile_tier_level(max_sub_layers_minus1, o); !e.ok())
        return e.error();
    if (auto e = p.skip_ue(); !e.ok()) // sps_seq_parameter_set_id
        return e.error();
    TRY_ASSIGN(chroma, r.ue());
    if (chroma > 3)
        return Err(EINVAL, "SPS: bad chroma_format_idc");
    o.chroma_format_idc = static_cast<uint8_t>(chroma);
    if (chroma == 3) {
        if (auto e = p.skip(1); !e.ok()) // separate_colour_plane_flag
            return e.error();
    }
    TRY_ASSIGN(w, r.ue());
    TRY_ASSIGN(h, r.ue());
    o.pic_width = w;
    o.pic_height = h;
    TRY_ASSIGN(conf, r.u(1));
    o.conformance_window_flag = conf != 0;
    if (conf) {
        TRY_ASSIGN(cl, r.ue());
        TRY_ASSIGN(cr, r.ue());
        TRY_ASSIGN(ct, r.ue());
        TRY_ASSIGN(cb, r.ue());
        o.conf_left = cl;
        o.conf_right = cr;
        o.conf_top = ct;
        o.conf_bottom = cb;
    }
    TRY_ASSIGN(bdl, r.ue());
    TRY_ASSIGN(bdc, r.ue());
    if (bdl > 8 || bdc > 8)
        return Err(EINVAL, "SPS: bit depth out of range");
    o.bit_depth_luma = bdl + 8;
    o.bit_depth_chroma = bdc + 8;
    TRY_ASSIGN(poc_lsb_m4, r.ue());
    if (poc_lsb_m4 > 12)
        return Err(EINVAL, "SPS: log2_max_pic_order_cnt_lsb out of range");
    o.log2_max_poc_lsb = static_cast<uint8_t>(poc_lsb_m4 + 4);
    TRY_ASSIGN(ordering_present, r.u(1));
    for (uint32_t i = ordering_present ? 0 : max_sub_layers_minus1; i <= max_sub_layers_minus1;
         ++i) {
        TRY_ASSIGN(dpb, r.ue());
        TRY_ASSIGN(reorder, r.ue());
        TRY_ASSIGN(latency, r.ue());
        if (i == (ordering_present ? 0u : max_sub_layers_minus1)) {
            o.max_dec_pic_buffering_minus1 = static_cast<uint8_t>(dpb);
            o.max_num_reorder_pics = static_cast<uint8_t>(reorder);
            o.max_latency_increase_plus1 = static_cast<uint8_t>(latency);
        }
    }
    for (int i = 0; i < 6; ++i) // coding/transform block sizes and hierarchy depths
        if (auto e = p.skip_ue(); !e.ok())
            return e.error();
    TRY_ASSIGN(scaling, r.u(1));
    if (scaling) {
        TRY_ASSIGN(present, r.u(1));
        if (present)
            if (auto e = p.scaling_list_data(); !e.ok())
                return e.error();
    }
    TRY_ASSIGN(amp, r.u(1));
    TRY_ASSIGN(sao, r.u(1));
    TRY_ASSIGN(pcm, r.u(1));
    o.amp = amp != 0;
    o.sao = sao != 0;
    o.pcm = pcm != 0;
    if (pcm) {
        if (auto e = p.skip(8); !e.ok()) // pcm bit depths
            return e.error();
        if (auto e = p.skip_ue(); !e.ok())
            return e.error();
        if (auto e = p.skip_ue(); !e.ok())
            return e.error();
        if (auto e = p.skip(1); !e.ok()) // pcm_loop_filter_disabled_flag
            return e.error();
    }
    TRY_ASSIGN(num_st_rps, r.ue());
    if (num_st_rps > 64)
        return Err(EINVAL, "SPS: too many short-term RPS");
    uint32_t num_delta_pocs[64] = {};
    for (uint32_t i = 0; i < num_st_rps; ++i)
        if (auto e = p.st_ref_pic_set(i, num_delta_pocs); !e.ok())
            return e.error();
    TRY_ASSIGN(lt_present, r.u(1));
    if (lt_present) {
        TRY_ASSIGN(num_lt, r.ue());
        if (num_lt > 32)
            return Err(EINVAL, "SPS: too many long-term ref pics");
        for (uint32_t i = 0; i < num_lt; ++i)
            if (auto e = p.skip(o.log2_max_poc_lsb + 1u); !e.ok())
                return e.error();
    }
    TRY_ASSIGN(tmvp, r.u(1));
    TRY_ASSIGN(strong, r.u(1));
    TRY_ASSIGN(vui, r.u(1));
    o.temporal_mvp = tmvp != 0;
    o.strong_intra = strong != 0;
    o.vui_present = vui != 0;
    if (!vui)
        return Ok(o);

    TRY_ASSIGN(aspect, r.u(1));
    if (aspect) {
        TRY_ASSIGN(idc, r.u(8));
        if (idc == 255)
            if (auto e = p.skip(32); !e.ok())
                return e.error();
    }
    TRY_ASSIGN(overscan, r.u(1));
    if (overscan)
        if (auto e = p.skip(1); !e.ok())
            return e.error();
    TRY_ASSIGN(vst, r.u(1));
    o.video_signal_type_present = vst != 0;
    if (vst) {
        TRY_ASSIGN(vf, r.u(3));
        TRY_ASSIGN(fr, r.u(1));
        TRY_ASSIGN(cd, r.u(1));
        o.video_format = static_cast<uint8_t>(vf);
        o.video_full_range_flag = fr != 0;
        o.colour_description_present = cd != 0;
        if (cd) {
            TRY_ASSIGN(cp, r.u(8));
            TRY_ASSIGN(tc, r.u(8));
            TRY_ASSIGN(mc, r.u(8));
            o.colour_primaries = static_cast<uint8_t>(cp);
            o.transfer_characteristics = static_cast<uint8_t>(tc);
            o.matrix_coefficients = static_cast<uint8_t>(mc);
        }
    }
    return Ok(o);
}

} // namespace maya
