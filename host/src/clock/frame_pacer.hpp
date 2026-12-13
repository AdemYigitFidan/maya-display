#pragma once

#include <cstdint>
#include <optional>

namespace maya {

enum class PacerState { Idle, Active };
enum class FrameKind { Normal, Refinement };

struct PacerAction {
    bool arm_vblank = false;
    bool disarm_vblank = false;
    std::optional<FrameKind> capture;
    bool force_idr = false;
};

// Pure state machine: no I/O, no clock. All times are microseconds passed in.
// Idle waits for XDamage (zero wakeups); Active is vblank-locked and captures
// whenever the FB_ID changed. One refinement frame is emitted after the screen
// has been static for refine_after_us, then the pacer returns to Idle.
// Backpressure coalesces changes into one later frame; encoded frames are
// never dropped (K-14).
class FramePacer {
  public:
    explicit FramePacer(uint64_t refine_after_us = 150000) : refine_after_us_(refine_after_us) {}

    PacerAction on_damage(uint64_t t_us);
    PacerAction on_vblank(uint64_t t_us, bool fb_changed);
    PacerAction on_sender_busy(bool busy);
    PacerAction on_idr_requested();
    // The capture requested by an earlier action failed: restore the consumed
    // IDR request / dirty flag so the frame is retried (re-activates from Idle).
    PacerAction on_capture_failed(FrameKind kind, bool force_idr, uint64_t t_us);
    PacerState state() const { return state_; }
    bool busy() const { return busy_; }
    bool dirty() const { return dirty_; }
    bool pending_idr() const { return pending_idr_; }

  private:
    PacerAction make_capture(FrameKind kind);

    uint64_t refine_after_us_;
    PacerState state_ = PacerState::Idle;
    bool busy_ = false;
    bool dirty_ = false;
    bool pending_idr_ = false;
    uint64_t last_change_us_ = 0;
};

} // namespace maya
