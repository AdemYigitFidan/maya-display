#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>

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
    // Cold-path hook, invoked after the error counter increments on every error path (size
    // mismatch, converter error, encoder error); never on success. Capture thread only; set it
    // before the loop starts. S08 wires it to FrameLoop::request_idr(), which is thread-safe and
    // legal inside on_frame (deferred): the pacer has already consumed the damage/Refinement for
    // the lost frame and nothing else would wake the loop to retry it.
    void set_on_error(std::function<void()> cb) { on_error_ = std::move(cb); }
    // Sets the pipeline-local flag only. The supported cross-thread IDR path is
    // FrameLoop::request_idr(), which reaches us as force_idr in on_frame().
    void request_idr() { pending_idr_.store(true, std::memory_order_relaxed); }
    const FrameRecord &last_record() const { return last_; }
    PipelineStats stats() const { return stats_; }
    // Thread-safe counters for the health line (relaxed atomics, no allocation).
    uint64_t frames_encoded() const { return frames_enc_.load(std::memory_order_relaxed); }
    uint64_t encode_errors() const { return errors_.load(std::memory_order_relaxed); }

  private:
    IFrameConverter &conv_;
    IEncoder &enc_;
    RcConfig cfg_;
    RateController rc_;
    uint32_t width_, height_;
    OnEncoded on_encoded_;
    std::atomic<bool> pending_idr_{false};
    std::function<void()> on_error_;
    FrameRecord last_{};
    PipelineStats stats_{};
    std::atomic<uint64_t> frames_enc_{0}, errors_{0};
};

} // namespace maya
