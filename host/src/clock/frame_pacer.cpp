#include "frame_pacer.hpp"

namespace maya {

PacerAction FramePacer::make_capture(FrameKind kind) {
    PacerAction a;
    a.capture = kind;
    if (pending_idr_) {
        a.force_idr = true;
        pending_idr_ = false;
    }
    return a;
}

PacerAction FramePacer::on_damage(uint64_t t_us) {
    PacerAction a;
    // A damage event means a repaint/flip is coming: reset the refinement timer.
    last_change_us_ = t_us;
    if (state_ == PacerState::Idle) {
        state_ = PacerState::Active;
        a.arm_vblank = true;
    }
    return a;
}

PacerAction FramePacer::on_vblank(uint64_t t_us, bool fb_changed) {
    if (state_ != PacerState::Active)
        return {};

    if (fb_changed) {
        last_change_us_ = t_us;
        if (busy_) {
            dirty_ = true;
            return {};
        }
        dirty_ = false;
        return make_capture(FrameKind::Normal);
    }
    if (!busy_ && (dirty_ || pending_idr_)) {
        dirty_ = false;
        return make_capture(FrameKind::Normal);
    }
    if (!busy_ && !dirty_ && t_us >= last_change_us_ &&
        t_us - last_change_us_ >= refine_after_us_) {
        PacerAction a = make_capture(FrameKind::Refinement);
        a.disarm_vblank = true;
        state_ = PacerState::Idle;
        return a;
    }
    return {};
}

PacerAction FramePacer::on_sender_busy(bool busy) {
    busy_ = busy;
    if (!busy && state_ == PacerState::Idle && pending_idr_)
        return make_capture(FrameKind::Normal);
    return {};
}

PacerAction FramePacer::on_idr_requested() {
    pending_idr_ = true;
    if (state_ == PacerState::Idle && !busy_)
        return make_capture(FrameKind::Normal);
    return {};
}

PacerAction FramePacer::on_capture_failed(FrameKind, bool force_idr, uint64_t t_us) {
    PacerAction a;
    if (force_idr)
        pending_idr_ = true;
    dirty_ = true; // next vblank captures even if the FB id did not change
    if (state_ == PacerState::Idle) {
        state_ = PacerState::Active;
        last_change_us_ = t_us;
        a.arm_vblank = true;
    }
    return a;
}

} // namespace maya
