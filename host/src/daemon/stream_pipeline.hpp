#pragma once
#include <xcb/xcb.h>

#include <cstdint>
#include <functional>
#include <memory>

#include "clock.hpp"
#include "config.hpp"
#include "drm_device.hpp"
#include "encode_pipeline.hpp"
#include "encoder.hpp"
#include "frame_converter.hpp"
#include "frame_loop.hpp"
#include "gpu_clock_boost.hpp"
#include "kms_plane_capture.hpp"
#include "randr.hpp"
#include "rate_controller.hpp"
#include "result.hpp"
#include "session_state.hpp"
#include "va_context.hpp"
#include "virtual_output.hpp"

namespace maya {

// Everything StreamPipeline borrows; all of it must outlive the pipeline. VaContext and
// DrmDevice are owned by the caller.
struct StreamEnv {
    DrmDevice &drm;
    VirtualOutput &out;
    VaContext &va;
    ClockBoostGovernor &gov;
    xcb_connection_t *req_conn; // request/reply connection (RandR queries)
    xcb_connection_t *ev_conn;  // dedicated event connection (FrameLoop)
    const Config &cfg;
};

struct StreamHooks {
    // Capture thread, after the pipeline's gate re-arm. The FrameRecord is the pipeline's
    // last_record() for this frame. The K-14 sender-busy wiring (Session) lives in here.
    std::function<void(const EncodedFrame &, const FrameRecord &)> on_encoded;
    // Capture thread. The governor's on_state_change is already wired inside.
    std::function<void(PacerState)> on_state;
    // Capture thread; must not block (post to a RandrEventWorker).
    std::function<void(const xcb_generic_event_t &)> on_randr;
    // Capture thread, once, when the FrameLoop dies on its own (not on stop()). Post-only.
    std::function<void(const Error &)> on_loop_exit;
};

// R8: the callback for EncodePipeline::set_on_error. Never calls into the pipeline; it only
// invokes `request_idr` (FrameLoop::request_idr in production), at most once per 100 ms burst
// unless the gate was re-armed by a successful frame.
std::function<void()> make_error_hook(IdrRetryGate &gate, std::function<uint64_t()> clock,
                                      std::function<void()> request_idr);

// Wraps an EncodePipeline callback: re-arms the R8 gate (a frame got through, so the next error
// may request an IDR at once) before forwarding. Capture thread only.
EncodePipeline::OnEncoded wrap_on_encoded(IdrRetryGate &gate, EncodePipeline::OnEncoded inner);

// capture -> converter -> encoder -> EncodePipeline -> FrameLoop for one mode and link.
class StreamPipeline {
  public:
    // Re-resolves the KMS path every call (the CRTC/plane can change across enable()s). The
    // virtual output must be enabled. The loop is created but not started.
    static Result<std::unique_ptr<StreamPipeline>> build(StreamEnv &env, const Mode &mode,
                                                         LinkClass link, StreamHooks hooks);

    Result<void> start();
    void stop(); // loop first; idempotent
    // Teardown order: loop -> FbCache.set_on_evict({}) -> pipeline -> converter -> encoder ->
    // capture.
    ~StreamPipeline();
    StreamPipeline(const StreamPipeline &) = delete;
    StreamPipeline &operator=(const StreamPipeline &) = delete;

    FrameLoop &loop() { return *loop_; }
    EncodePipeline &pipeline() { return *pipeline_; }
    const RcConfig &rc() const { return rc_; }
    // Desktop-space rect of the virtual output at build time.
    Rect rect() const { return rect_; }
    uint32_t enc_w() const { return w_; }
    uint32_t enc_h() const { return h_; }

  private:
    StreamPipeline() = default;

    uint32_t w_ = 0, h_ = 0;
    RcConfig rc_{};
    Rect rect_{};
    IdrRetryGate gate_; // capture thread only
    // Declaration order = construction order; ~StreamPipeline() resets in the reverse.
    std::unique_ptr<KmsPlaneCapture> capture_;
    std::unique_ptr<IFrameConverter> conv_;
    std::unique_ptr<IEncoder> enc_;
    std::unique_ptr<EncodePipeline> pipeline_;
    std::unique_ptr<FrameLoop> loop_;
    bool started_ = false;
};

} // namespace maya
