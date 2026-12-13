#include "encode_pipeline.hpp"

#include <algorithm>
#include <cerrno>
#include <utility>

#include "clock.hpp"

namespace maya {

EncodePipeline::EncodePipeline(IFrameConverter &conv, IEncoder &enc, const RcConfig &rc,
                               uint32_t width, uint32_t height, OnEncoded on_encoded)
    : conv_(conv), enc_(enc), cfg_(rc), rc_(rc), width_(width), height_(height),
      on_encoded_(std::move(on_encoded)) {}

Result<void> EncodePipeline::on_frame(const CapturedFrame &frame, FrameKind kind, bool force_idr) {
    if (frame.src.w != width_ || frame.src.h != height_) {
        ++stats_.errors;
        errors_.fetch_add(1, std::memory_order_relaxed);
        if (force_idr)
            pending_idr_.store(true, std::memory_order_relaxed); // FrameLoop ignores our result
        if (on_error_)
            on_error_();
        return Err(EINVAL, "captured frame size does not match the encoder size");
    }
    const uint64_t t0 = now_us();

    auto surf = conv_.to_nv12(frame);
    if (!surf.ok()) {
        ++stats_.errors;
        errors_.fetch_add(1, std::memory_order_relaxed);
        if (force_idr)
            pending_idr_.store(true, std::memory_order_relaxed);
        if (on_error_)
            on_error_();
        return surf.error();
    }
    const ConvertTiming ct = conv_.last_timing();

    const bool idr =
        force_idr || pending_idr_.load(std::memory_order_relaxed) || enc_.idr_pending();
    const uint8_t qp = rc_.next_qp(kind, idr, 1.0);
    FrameParams fp;
    fp.kind = kind;
    fp.force_idr = idr;
    fp.qp = qp;

    auto res = enc_.encode(surf.value(), fp);
    if (!res.ok()) {
        ++stats_.errors;
        errors_.fetch_add(1, std::memory_order_relaxed);
        enc_.request_idr();
        pending_idr_.store(true, std::memory_order_relaxed);
        if (on_error_)
            on_error_();
        return res.error();
    }
    const EncodedFrame &ef = res.value();
    pending_idr_.store(false, std::memory_order_relaxed);

    const auto bytes = static_cast<uint32_t>(ef.data.size());
    rc_.on_encoded(kind, ef.keyframe, bytes, ef.qp, frame.t_vblank_us);

    ++stats_.frames;
    frames_enc_.fetch_add(1, std::memory_order_relaxed);
    stats_.bytes += bytes;
    stats_.qp_min_seen = std::min(stats_.qp_min_seen, ef.qp);
    stats_.qp_max_seen = std::max(stats_.qp_max_seen, ef.qp);
    if (ef.keyframe) {
        ++stats_.idr;
        if (bytes > cfg_.idr_cap_bytes)
            ++stats_.over_cap_idr;
    } else if (kind == FrameKind::Refinement) {
        ++stats_.refinements;
        if (bytes > cfg_.refine_cap_bytes)
            ++stats_.over_cap_refine;
    } else if (bytes > cfg_.p_cap_bytes) {
        ++stats_.over_cap_p;
    }

    last_.kind = kind;
    last_.idr = ef.keyframe;
    last_.qp = ef.qp;
    last_.bytes = bytes;
    last_.t.import_us = ct.import_us;
    last_.t.vpp_us = ct.vpp_us;
    last_.t.encode_us = static_cast<uint32_t>(ef.encode_us);
    last_.t.total_us = static_cast<uint32_t>(now_us() - t0);
    last_.t_capture_us = frame.t_vblank_us;

    if (on_encoded_)
        on_encoded_(ef, frame.t_vblank_us);
    return Ok();
}

} // namespace maya
