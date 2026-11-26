#pragma once
#include <cstdint>
#include <functional>

#include "encoder.hpp"
#include "frame_converter.hpp"
#include "frame_pacer.hpp"
#include "kms_plane_capture.hpp"
#include "rate_controller.hpp"
#include "result.hpp"

namespace maya {

struct StageTimes {
    uint32_t import_us = 0, vpp_us = 0, encode_us = 0, total_us = 0;
};

struct FrameRecord {
    FrameKind kind = FrameKind::Normal;
    bool idr = false;
    uint8_t qp = 0;
    uint32_t bytes = 0;
    StageTimes t{};
    uint64_t t_capture_us = 0;
};

// Lock-free: written on the capture thread only. Read stats() only while the loop is stopped
// (or from the capture thread).
struct PipelineStats {
    uint64_t frames = 0, idr = 0, refinements = 0, errors = 0, bytes = 0;
    uint64_t over_cap_p = 0, over_cap_idr = 0, over_cap_refine = 0; // vs. RcConfig caps
    uint8_t qp_min_seen = 255, qp_max_seen = 0;
};

// Capture-thread pipeline: converter -> rate control -> encoder -> callback. An encoded frame is
// never dropped (K-14); on a converter/encoder error the callback is not invoked and the next
// frame is forced to be an IDR. No heap allocation on the success path.
class EncodePipeline {
  public:
    // The EncodedFrame data is valid only during the callback.
    using OnEncoded = std::function<void(const EncodedFrame &, uint64_t t_capture_us)>;

    EncodePipeline(IFrameConverter &conv, IEncoder &enc, const RcConfig &rc, uint32_t width,
                   uint32_t height, OnEncoded on_encoded);

    // Wrap into FrameLoopCallbacks::on_frame (capture thread).
    Result<void> on_frame(const CapturedFrame &frame, FrameKind kind, bool force_idr);
    // Wire to FbCache::set_on_evict; must run on the capture thread.
    void on_evict(uint32_t fb_id) { conv_.on_evict(fb_id); }
    // Capture thread only (same thread as on_frame).
    void request_idr() { pending_idr_ = true; }
    const FrameRecord &last_record() const { return last_; }
    PipelineStats stats() const { return stats_; }

  private:
    IFrameConverter &conv_;
    IEncoder &enc_;
    RcConfig cfg_;
    RateController rc_;
    uint32_t width_, height_;
    OnEncoded on_encoded_;
    bool pending_idr_ = false;
    FrameRecord last_{};
    PipelineStats stats_{};
};

} // namespace maya
