#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

// drmWaitVBlank type bits selecting the CRTC: index 0 -> none, 1 -> SECONDARY,
// n >= 2 -> HIGH_CRTC bits.
unsigned vblank_type_flags(uint32_t crtc_index);

// EBUSY is retried every 50 ms for up to 2 s after the first attempt; any other
// error (or a timeout) is fatal (nullopt).
std::optional<uint64_t> vblank_retry_delay_us(int err, uint64_t elapsed_us);

// Pure decision logic for the lost-vblank watchdog (FrameLoop). A vblank EVENT request that stays
// pending for kTimeoutUs (three 60 Hz frames) is declared lost (the kernel may drop pending events
// across modesets or DPMS): the caller re-arms. Once kFatalUs of waiting has been lost without one
// delivered event, it is fatal. Each loss contributes at most 2 * kTimeoutUs, so a request that
// sat unchecked while the loop was idle cannot use up the budget by itself.
class VblankWatchdog {
  public:
    enum class Action { None, Rearm, Fail };
    static constexpr uint64_t kTimeoutUs = 50'000;
    static constexpr uint64_t kFatalUs = 1'000'000;

    void on_armed(uint64_t now_us) { pending_since_ = now_us; }
    void on_event() {
        pending_since_.reset();
        consecutive_ = 0;
        lost_us_ = 0;
    }
    // A pending request that is abandoned without a timeout (e.g. re-armed after a RandR change).
    void on_abandoned() { pending_since_.reset(); }
    Action check(uint64_t now_us) {
        if (!pending_since_ || now_us < *pending_since_ || now_us - *pending_since_ < kTimeoutUs)
            return Action::None;
        lost_us_ += std::min(now_us - *pending_since_, 2 * kTimeoutUs);
        pending_since_.reset();
        ++consecutive_;
        return lost_us_ >= kFatalUs ? Action::Fail : Action::Rearm;
    }
    // Time until the pending request counts as lost; nullopt when nothing is pending.
    std::optional<uint64_t> remaining_us(uint64_t now_us) const {
        if (!pending_since_)
            return std::nullopt;
        const uint64_t deadline = *pending_since_ + kTimeoutUs;
        return deadline > now_us ? deadline - now_us : 0;
    }
    unsigned consecutive() const { return consecutive_; }
    uint64_t lost_us() const { return lost_us_; }
    bool pending() const { return pending_since_.has_value(); }

  private:
    std::optional<uint64_t> pending_since_;
    unsigned consecutive_ = 0;
    uint64_t lost_us_ = 0;
};

// What VblankWaiter::wait() does with its pending request before polling. A modeset makes the
// CRTC's vblank counter jump, so a request armed before it targets an unreachable sequence and is
// never delivered: after VblankWatchdog::kTimeoutUs pending it is abandoned and re-armed (same
// threshold as the FrameLoop watchdog; do not duplicate the number).
enum class VblankArmDecision { Keep, Arm, Rearm };
VblankArmDecision decide_waiter_arm(bool pending, uint32_t pending_index, uint32_t crtc_index,
                                    uint64_t armed_us, uint64_t now_us);

// Settle predicate for "the resolved CRTC delivers real vblanks": fed with the result of each
// relative-1 vblank wait. A wait is live when it took at least kMinElapsedUs or the sequence
// advanced against the previous wait (a counter jump across a modeset counts as an advance).
// kNeeded consecutive live waits settle; anything else resets.
class VblankSettle {
  public:
    static constexpr uint64_t kMinElapsedUs = 2000;
    static constexpr unsigned kNeeded = 2;

    bool feed(uint32_t seq, uint64_t elapsed_us) {
        const bool live = elapsed_us >= kMinElapsedUs || (has_prev_ && seq != prev_seq_);
        prev_seq_ = seq;
        has_prev_ = true;
        live_ = live ? live_ + 1 : 0;
        return live_ >= kNeeded;
    }
    // The wait failed or timed out, or the CRTC changed: start over.
    void reset() {
        live_ = 0;
        has_prev_ = false;
    }

  private:
    bool has_prev_ = false;
    uint32_t prev_seq_ = 0;
    unsigned live_ = 0;
};

struct VblankSample {
    uint32_t seq = 0;
    uint64_t elapsed_us = 0;
};

// Event-based vblank wait on a PRIVATE DRM fd (its own drm_file: pending events never reach the
// FrameLoop's fd, and closing it cancels them). wait() polls for at most timeout_ms.
class VblankWaiter {
  public:
    static Result<VblankWaiter> open(const std::string &card_node_path);
    VblankWaiter(VblankWaiter &&) noexcept = default;
    VblankWaiter &operator=(VblankWaiter &&) noexcept = default;
    // Arms a relative-1 request when none is in flight (or the CRTC index changed), then waits.
    // nullopt = no event within timeout_ms (the request stays pending for the next call).
    Result<std::optional<VblankSample>> wait(uint32_t crtc_index, int timeout_ms);

  private:
    explicit VblankWaiter(UniqueFd fd, std::string path)
        : fd_(std::move(fd)), path_(std::move(path)) {}
    UniqueFd fd_;
    std::string path_;
    bool pending_ = false;
    uint32_t pending_index_ = 0;
    uint64_t token_ = 0;
    uint64_t armed_us_ = 0;
};

} // namespace maya
