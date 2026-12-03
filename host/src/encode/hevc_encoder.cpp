#include "hevc_encoder.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "clock.hpp"
#include "log.hpp"

namespace maya {
namespace {

constexpr uint32_t kMinCodedBuf = 2u * 1024 * 1024;
constexpr size_t kPool = 2; // recon surfaces and coded buffers
constexpr uint32_t kInvalidIdx = 0xff;

Error va_err(const char *what, VAStatus st) {
    return Err(EIO, std::string(what) + " failed: " + vaErrorStr(st));
}

// Per-frame VA buffers, destroyed on scope exit (success or error).
class FrameBufs {
  public:
    explicit FrameBufs(VADisplay d, VAContextID c) : dpy_(d), ctx_(c) {}
    FrameBufs(const FrameBufs &) = delete;
    FrameBufs &operator=(const FrameBufs &) = delete;
    ~FrameBufs() {
        for (size_t i = 0; i < n_; ++i)
            vaDestroyBuffer(dpy_, ids_[i]);
    }
    VAStatus add(VABufferType type, unsigned size, const void *data) {
        VABufferID id = VA_INVALID_ID;
        const VAStatus st =
            vaCreateBuffer(dpy_, ctx_, type, size, 1, const_cast<void *>(data), &id);
        if (st != VA_STATUS_SUCCESS)
            return st;
        if (n_ >= ids_.size()) {
            vaDestroyBuffer(dpy_, id); // slot array full: do not leak the new id
            return VA_STATUS_ERROR_ALLOCATION_FAILED;
        }
        ids_[n_++] = id;
        return st;
    }
    VABufferID *data() { return ids_.data(); }
    int count() const { return static_cast<int>(n_); }

  private:
    VADisplay dpy_;
    VAContextID ctx_;
    std::array<VABufferID, 8> ids_{};
    size_t n_ = 0;
};

class HevcEncoder final : public IEncoder {
  public:
    explicit HevcEncoder(VaContext &va) : dpy_(va.display()), caps_(va.caps()) {}
    ~HevcEncoder() override { release(); }
    HevcEncoder(const HevcEncoder &) = delete;
    HevcEncoder &operator=(const HevcEncoder &) = delete;

    Result<void> configure(const EncoderConfig &cfg) override;
    Result<EncodedFrame> encode(VASurfaceID nv12, const FrameParams &fp) override;
    // The supported cross-thread IDR path is FrameLoop::request_idr(); these are capture-thread
    // calls, the atomic only keeps a stray cross-thread flag set data-race free.
    void request_idr() override { idr_pending_.store(true, std::memory_order_relaxed); }
    bool idr_pending() const override { return idr_pending_.load(std::memory_order_relaxed); }

  private:
    void release();
    void unmap_coded();
    Result<EncodedFrame> encode_impl(VASurfaceID nv12, const FrameParams &fp);

    VADisplay dpy_;
    VaCaps caps_;
    EncoderConfig cfg_{};
    HevcSeq seq_{};
    HevcPic pic_{};
    bool configured_ = false;

    VAConfigID config_ = VA_INVALID_ID;
    VAContextID context_ = VA_INVALID_ID;
    std::array<VASurfaceID, kPool> recon_{};
    size_t recon_made_ = 0;
    std::array<VABufferID, kPool> coded_{};
    size_t coded_made_ = 0;
    std::vector<uint8_t> scratch_;
    uint32_t ctus_ = 0;

    // VPS + SPS + PPS, written once per configure.
    std::array<uint8_t, 1024> ps_{};
    size_t ps_len_ = 0;
    std::array<uint8_t, 128> slice_hdr_{};

    std::atomic<bool> idr_pending_{true};
    uint32_t poc_ = 0;
    size_t cur_ = 0; // index of the recon surface / coded buffer used by the next frame
    VABufferID mapped_ = VA_INVALID_ID;
    bool use_sync_buffer_ = true;
};

void HevcEncoder::unmap_coded() {
    if (mapped_ != VA_INVALID_ID) {
        vaUnmapBuffer(dpy_, mapped_);
        mapped_ = VA_INVALID_ID;
    }
}

void HevcEncoder::release() {
    unmap_coded();
    for (size_t i = 0; i < coded_made_; ++i)
        vaDestroyBuffer(dpy_, coded_[i]);
    coded_made_ = 0;
    if (context_ != VA_INVALID_ID)
        vaDestroyContext(dpy_, context_);
    context_ = VA_INVALID_ID;
    if (recon_made_ > 0)
        vaDestroySurfaces(dpy_, recon_.data(), static_cast<int>(recon_made_));
    recon_made_ = 0;
    if (config_ != VA_INVALID_ID)
        vaDestroyConfig(dpy_, config_);
    config_ = VA_INVALID_ID;
    configured_ = false;
}

Result<void> HevcEncoder::configure(const EncoderConfig &cfg) {
    release();
    idr_pending_.store(true, std::memory_order_relaxed);
    if (cfg.width == 0 || cfg.height == 0 || cfg.coded_width < cfg.width ||
        cfg.coded_height < cfg.height)
        return Err(EINVAL, "invalid encoder size");
    if (cfg.rc != RcMode::Cqp)
        return Err(ENOTSUP, "only CQP rate control is implemented");
    cfg_ = cfg;
    seq_ = make_hevc_seq(cfg, caps_.hevc_features, caps_.hevc_block_sizes);
    pic_ = HevcPic{};
    pic_.init_qp = cfg.init_qp;

    // Parameter sets, written once; they are re-sent in-band with every IDR.
    {
        std::span<uint8_t> out(ps_);
        size_t off = 0;
        auto vps = write_hevc_vps(seq_, out);
        if (!vps.ok())
            return vps.error();
        off += vps.value();
        auto sps = write_hevc_sps(seq_, out.subspan(off));
        if (!sps.ok())
            return sps.error();
        off += sps.value();
        auto pps = write_hevc_pps(pic_, out.subspan(off));
        if (!pps.ok())
            return pps.error();
        ps_len_ = off + pps.value();
    }
    const uint32_t ctb = 1u << seq_.ctb_log2;
    ctus_ = ((cfg.coded_width + ctb - 1) / ctb) * ((cfg.coded_height + ctb - 1) / ctb);

    VAConfigAttrib at[3];
    std::memset(at, 0, sizeof at);
    at[0].type = VAConfigAttribRTFormat;
    at[0].value = VA_RT_FORMAT_YUV420;
    at[1].type = VAConfigAttribRateControl;
    at[1].value = VA_RC_CQP;
    at[2].type = VAConfigAttribEncPackedHeaders;
    at[2].value = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_SLICE;
    VAStatus st = vaCreateConfig(dpy_, VAProfileHEVCMain, VAEntrypointEncSlice, at, 3, &config_);
    if (st != VA_STATUS_SUCCESS) {
        release();
        return va_err("vaCreateConfig(HEVC enc)", st);
    }
    st = vaCreateSurfaces(dpy_, VA_RT_FORMAT_YUV420, cfg.coded_width, cfg.coded_height,
                          recon_.data(), static_cast<unsigned>(kPool), nullptr, 0);
    if (st != VA_STATUS_SUCCESS) {
        release();
        return va_err("vaCreateSurfaces(recon)", st);
    }
    recon_made_ = kPool;
    // Render targets: the recon surfaces only. If the driver rejects the (external) NV12 input
    // in vaBeginPicture, the converter pool has to be added here (checked on the first hw run).
    st = vaCreateContext(dpy_, config_, static_cast<int>(cfg.coded_width),
                         static_cast<int>(cfg.coded_height), VA_PROGRESSIVE, recon_.data(),
                         static_cast<int>(kPool), &context_);
    if (st != VA_STATUS_SUCCESS) {
        release();
        return va_err("vaCreateContext(HEVC enc)", st);
    }
    const uint32_t coded_size_bytes =
        std::max(kMinCodedBuf, cfg.coded_width * cfg.coded_height / 2);
    for (size_t i = 0; i < kPool; ++i) {
        st = vaCreateBuffer(dpy_, context_, VAEncCodedBufferType, coded_size_bytes, 1, nullptr,
                            &coded_[i]);
        if (st != VA_STATUS_SUCCESS) {
            release();
            return va_err("vaCreateBuffer(coded)", st);
        }
        ++coded_made_;
    }
    scratch_.assign(coded_size_bytes, 0);
    poc_ = 0;
    cur_ = 0;
    configured_ = true;
    return Ok();
}

Result<EncodedFrame> HevcEncoder::encode(VASurfaceID nv12, const FrameParams &fp) {
    if (!configured_)
        return Err(EINVAL, "encoder not configured");
    unmap_coded(); // the previous frame's data is no longer valid
    auto r = encode_impl(nv12, fp);
    if (!r.ok()) {
        unmap_coded();
        idr_pending_.store(
            true, std::memory_order_relaxed); // the reference chain cannot be trusted any more
    }
    return r;
}

Result<EncodedFrame> HevcEncoder::encode_impl(VASurfaceID nv12, const FrameParams &fp) {
    const uint64_t t0 = now_us();
    const uint8_t qp = std::min<uint8_t>(fp.qp, 51);
    const bool idr = fp.force_idr || idr_pending_.load(std::memory_order_relaxed);
    if (idr)
        poc_ = 0;
    else
        ++poc_;

    const size_t cur = cur_, prev = (cur_ + 1) % kPool;
    const VASurfaceID cur_surf = recon_[cur];
    const int qp_delta = static_cast<int>(qp) - static_cast<int>(pic_.init_qp);

    FrameBufs bufs(dpy_, context_);
    VAStatus st;

    // Order follows FFmpeg vaapi_encode_h265: sequence, picture, packed sequence header (IDR),
    // packed slice header, slice.
    if (idr) {
        VAEncSequenceParameterBufferHEVC sp;
        std::memset(&sp, 0, sizeof sp);
        sp.general_profile_idc = 1;
        sp.general_level_idc = seq_.level_idc;
        sp.intra_period = UINT32_MAX;
        sp.intra_idr_period = UINT32_MAX;
        sp.ip_period = 1;
        sp.bits_per_second = 0;
        sp.pic_width_in_luma_samples = static_cast<uint16_t>(seq_.coded_width);
        sp.pic_height_in_luma_samples = static_cast<uint16_t>(seq_.coded_height);
        sp.seq_fields.bits.chroma_format_idc = 1;
        sp.seq_fields.bits.strong_intra_smoothing_enabled_flag = seq_.strong_intra;
        sp.seq_fields.bits.amp_enabled_flag = seq_.amp;
        sp.seq_fields.bits.sample_adaptive_offset_enabled_flag = seq_.sao;
        sp.seq_fields.bits.low_delay_seq = 1;
        sp.log2_min_luma_coding_block_size_minus3 = 0;
        sp.log2_diff_max_min_luma_coding_block_size = static_cast<uint8_t>(seq_.ctb_log2 - 3);
        sp.log2_min_transform_block_size_minus2 = 0;
        sp.log2_diff_max_min_transform_block_size = static_cast<uint8_t>(seq_.tb_max_log2 - 2);
        sp.max_transform_hierarchy_depth_inter = seq_.depth_inter;
        sp.max_transform_hierarchy_depth_intra = seq_.depth_intra;
        sp.vui_parameters_present_flag = 1;
        if ((st = bufs.add(VAEncSequenceParameterBufferType, sizeof sp, &sp)) != VA_STATUS_SUCCESS)
            return va_err("vaCreateBuffer(sequence)", st);
    }

    VAEncPictureParameterBufferHEVC pp;
    std::memset(&pp, 0, sizeof pp);
    pp.decoded_curr_pic.picture_id = cur_surf;
    pp.decoded_curr_pic.pic_order_cnt = static_cast<int32_t>(poc_);
    for (auto &rf : pp.reference_frames) {
        rf.picture_id = VA_INVALID_SURFACE;
        rf.flags = VA_PICTURE_HEVC_INVALID;
    }
    if (!idr) {
        pp.reference_frames[0].picture_id = recon_[prev];
        pp.reference_frames[0].pic_order_cnt = static_cast<int32_t>(poc_) - 1;
        pp.reference_frames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
    }
    pp.coded_buf = coded_[cur];
    pp.collocated_ref_pic_index = kInvalidIdx;
    pp.pic_init_qp = static_cast<uint8_t>(pic_.init_qp);
    pp.nal_unit_type = idr ? 19 : 1; // IDR_W_RADL / TRAIL_R
    pp.pic_fields.bits.idr_pic_flag = idr;
    pp.pic_fields.bits.coding_type = idr ? 1 : 2;
    pp.pic_fields.bits.reference_pic_flag = 1;
    pp.pic_fields.bits.cu_qp_delta_enabled_flag = pic_.cu_qp_delta_enabled;
    pp.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1;
    if ((st = bufs.add(VAEncPictureParameterBufferType, sizeof pp, &pp)) != VA_STATUS_SUCCESS)
        return va_err("vaCreateBuffer(picture)", st);

    if (idr) {
        VAEncPackedHeaderParameterBuffer ph;
        std::memset(&ph, 0, sizeof ph);
        ph.type = VAEncPackedHeaderSequence;
        ph.bit_length = static_cast<uint32_t>(ps_len_ * 8);
        ph.has_emulation_bytes = 1;
        if ((st = bufs.add(VAEncPackedHeaderParameterBufferType, sizeof ph, &ph)) !=
            VA_STATUS_SUCCESS)
            return va_err("vaCreateBuffer(packed seq param)", st);
        if ((st = bufs.add(VAEncPackedHeaderDataBufferType, static_cast<unsigned>(ps_len_),
                           ps_.data())) != VA_STATUS_SUCCESS)
            return va_err("vaCreateBuffer(packed seq data)", st);
    }

    // The packed slice header goes with every frame: without it Mesa emits no parameter sets
    // and ignores the slice_qp_delta of our packed data (G11). Same QP as the VA slice param.
    HevcSliceHdr sh;
    sh.idr = idr;
    sh.poc = poc_;
    sh.slice_qp_delta = qp_delta;
    auto sl_len = write_hevc_slice_header(sh, seq_, std::span<uint8_t>(slice_hdr_));
    if (!sl_len.ok())
        return sl_len.error();
    {
        VAEncPackedHeaderParameterBuffer ph;
        std::memset(&ph, 0, sizeof ph);
        ph.type = VAEncPackedHeaderSlice;
        ph.bit_length = static_cast<uint32_t>(sl_len.value() * 8);
        ph.has_emulation_bytes = 1;
        if ((st = bufs.add(VAEncPackedHeaderParameterBufferType, sizeof ph, &ph)) !=
            VA_STATUS_SUCCESS)
            return va_err("vaCreateBuffer(packed slice param)", st);
        if ((st = bufs.add(VAEncPackedHeaderDataBufferType, static_cast<unsigned>(sl_len.value()),
                           slice_hdr_.data())) != VA_STATUS_SUCCESS)
            return va_err("vaCreateBuffer(packed slice data)", st);
    }

    VAEncSliceParameterBufferHEVC sl;
    std::memset(&sl, 0, sizeof sl);
    sl.slice_segment_address = 0;
    sl.num_ctu_in_slice = ctus_;
    sl.slice_type = idr ? 2 : 1; // I / P
    for (size_t k = 0; k < 15; ++k) {
        sl.ref_pic_list0[k].picture_id = VA_INVALID_SURFACE;
        sl.ref_pic_list0[k].flags = VA_PICTURE_HEVC_INVALID;
        sl.ref_pic_list1[k].picture_id = VA_INVALID_SURFACE;
        sl.ref_pic_list1[k].flags = VA_PICTURE_HEVC_INVALID;
    }
    if (!idr)
        sl.ref_pic_list0[0] = pp.reference_frames[0];
    sl.max_num_merge_cand = 5;
    sl.slice_qp_delta = static_cast<int8_t>(qp_delta);
    sl.slice_fields.bits.last_slice_of_pic_flag = 1;
    sl.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag = 1;
    sl.slice_fields.bits.collocated_from_l0_flag = 1;
    sl.slice_fields.bits.slice_sao_luma_flag = seq_.sao;
    sl.slice_fields.bits.slice_sao_chroma_flag = seq_.sao;
    if ((st = bufs.add(VAEncSliceParameterBufferType, sizeof sl, &sl)) != VA_STATUS_SUCCESS)
        return va_err("vaCreateBuffer(slice)", st);

    if ((st = vaBeginPicture(dpy_, context_, nv12)) != VA_STATUS_SUCCESS)
        return va_err("vaBeginPicture", st);
    if ((st = vaRenderPicture(dpy_, context_, bufs.data(), bufs.count())) != VA_STATUS_SUCCESS) {
        vaEndPicture(dpy_, context_); // leave the context out-of-picture before the forced IDR
        return va_err("vaRenderPicture", st);
    }
    if ((st = vaEndPicture(dpy_, context_)) != VA_STATUS_SUCCESS)
        return va_err("vaEndPicture", st);

    if (use_sync_buffer_) {
        st = vaSyncBuffer(dpy_, coded_[cur], UINT64_MAX);
        if (st == VA_STATUS_ERROR_UNIMPLEMENTED) {
            MAYA_LOG(LogLevel::Info, "encode", "vaSyncBuffer unimplemented, using vaSyncSurface");
            use_sync_buffer_ = false;
        } else if (st != VA_STATUS_SUCCESS) {
            return va_err("vaSyncBuffer", st);
        }
    }
    if (!use_sync_buffer_ && (st = vaSyncSurface(dpy_, nv12)) != VA_STATUS_SUCCESS)
        return va_err("vaSyncSurface", st);

    VACodedBufferSegment *seg = nullptr;
    if ((st = vaMapBuffer(dpy_, coded_[cur], reinterpret_cast<void **>(&seg))) != VA_STATUS_SUCCESS)
        return va_err("vaMapBuffer(coded)", st);
    if (!seg) {
        vaUnmapBuffer(dpy_, coded_[cur]);
        return Err(EIO, "coded buffer has no segment");
    }
    EncodedFrame out;
    if (!seg->next) {
        mapped_ = coded_[cur];
        out.data = std::span<const uint8_t>(static_cast<const uint8_t *>(seg->buf), seg->size);
    } else {
        // Several segments: gather into scratch_ and unmap right away.
        size_t total = 0;
        for (const VACodedBufferSegment *s = seg; s;
             s = static_cast<VACodedBufferSegment *>(s->next)) {
            if (total + s->size > scratch_.size()) {
                vaUnmapBuffer(dpy_, coded_[cur]);
                return Err(EOVERFLOW, "coded frame larger than the scratch buffer");
            }
            std::memcpy(scratch_.data() + total, s->buf, s->size);
            total += s->size;
        }
        vaUnmapBuffer(dpy_, coded_[cur]);
        out.data = std::span<const uint8_t>(scratch_.data(), total);
    }
    out.keyframe = idr;
    out.refinement = fp.kind == FrameKind::Refinement;
    out.qp = qp;
    out.encode_us = now_us() - t0;

    idr_pending_.store(false, std::memory_order_relaxed);
    cur_ = prev;
    return out;
}

} // namespace

EncoderConfig make_encoder_config(uint32_t w, uint32_t h) {
    EncoderConfig c;
    c.width = w;
    c.height = h;
    const Size cs = coded_size(w, h);
    c.coded_width = cs.w;
    c.coded_height = cs.h;
    return c;
}

HevcSeq make_hevc_seq(const EncoderConfig &cfg, uint32_t hevc_features, uint32_t hevc_block_sizes) {
    HevcSeq s;
    s.width = cfg.width;
    s.height = cfg.height;
    s.coded_width = cfg.coded_width;
    s.coded_height = cfg.coded_height;
    s.full_range = cfg.full_range;
    if (hevc_features != 0) {
        VAConfigAttribValEncHEVCFeatures f;
        f.value = hevc_features;
        s.amp = f.bits.amp == VA_FEATURE_REQUIRED;
        s.sao = f.bits.sao == VA_FEATURE_REQUIRED;
        s.strong_intra = f.bits.strong_intra_smoothing != VA_FEATURE_NOT_SUPPORTED;
    } else {
        s.amp = false;
        s.sao = false;
        s.strong_intra = true; // attribute missing: same default as the S02 spike
    }
    s.ctb_log2 = 6;
    s.tb_max_log2 = 5;
    if (hevc_block_sizes != 0) {
        VAConfigAttribValEncHEVCBlockSizes b;
        b.value = hevc_block_sizes;
        if (b.bits.log2_max_coding_tree_block_size_minus3)
            s.ctb_log2 = static_cast<uint8_t>(b.bits.log2_max_coding_tree_block_size_minus3 + 3);
        if (b.bits.log2_max_luma_transform_block_size_minus2)
            s.tb_max_log2 =
                static_cast<uint8_t>(b.bits.log2_max_luma_transform_block_size_minus2 + 2);
        if (s.tb_max_log2 > s.ctb_log2)
            s.tb_max_log2 = s.ctb_log2;
        s.depth_inter = static_cast<uint8_t>(b.bits.max_max_transform_hierarchy_depth_inter);
        s.depth_intra = static_cast<uint8_t>(b.bits.max_max_transform_hierarchy_depth_intra);
    }
    return s;
}

std::unique_ptr<IEncoder> make_hevc_encoder(VaContext &va) {
    return std::make_unique<HevcEncoder>(va);
}

} // namespace maya
