#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#include "encoder.hpp"
#include "session_state.hpp"
#include "video_sender.hpp"

namespace maya {

// Largest video payload the sender holds. It matches the tablet's access-unit slot
// (kAuSlotBytes) and is independent of the rate-control caps: those are targets, not bounds, and
// an encoded frame must never be dropped because it overshot one (K-14).
inline constexpr size_t kSenderBufferBytes = 2u << 20;

inline VideoSenderOptions session_sender_options() {
    VideoSenderOptions o;
    o.buffer_bytes = kSenderBufferBytes;
    return o;
}

// "rejected=N rejected_oversize=.. rejected_busy=.. rejected_no_client=.." for the log lines.
inline std::string format_rejects(uint64_t oversize, uint64_t busy, uint64_t no_client) {
    char buf[160];
    std::snprintf(buf, sizeof buf,
                  "rejected=%llu rejected_oversize=%llu rejected_busy=%llu rejected_no_client=%llu",
                  static_cast<unsigned long long>(oversize + busy + no_client),
                  static_cast<unsigned long long>(oversize), static_cast<unsigned long long>(busy),
                  static_cast<unsigned long long>(no_client));
    return buf;
}

// "An IDR is owed": set when an encoded frame could not be delivered (the reference chain is
// broken), cleared only when a keyframe has been accepted by the sender. The IDR request itself is
// rate limited, so this remembers it until it can be repeated: at the next accepted frame (capture
// thread) or, on a static desktop with no next frame, by the session thread through retry_due().
class IdrDebt {
  public:
    static constexpr uint64_t kRetryGapUs = 100'000;

    void owe() { owed_.store(true, std::memory_order_release); }
    void settle() { owed_.store(false, std::memory_order_release); }
    bool owed() const { return owed_.load(std::memory_order_acquire); }
    // Session thread only: true at most once per kRetryGapUs while the IDR is owed.
    bool retry_due(uint64_t now_us) {
        if (!owed())
            return false;
        if (last_retry_us_ && now_us - *last_retry_us_ < kRetryGapUs)
            return false;
        last_retry_us_ = now_us;
        return true;
    }

  private:
    std::atomic<bool> owed_{false};
    std::optional<uint64_t> last_retry_us_;
};

// K-14 submit step of the encode callback (capture thread). `loop` needs set_sender_busy(bool) and
// request_idr(); `sender` needs try_submit(frame, t_capture_us, seq) -> bool.
//
// The loop is told "sender busy" BEFORE the submit so that it never produces a second frame while
// this one is in flight; on a reject the flag is cleared again and, because the frame was
// encoded but not delivered, an IDR becomes owed (IdrDebt). Every request goes through the R8
// gate: FrameLoop::apply has no useful bound of its own, so an IDR is never requested
// unconditionally from here. The gate is not thread-safe: capture thread only.
// Returns true when the frame was accepted by the sender.
template <class Loop, class Sender>
bool submit_or_idr(Loop &loop, Sender &sender, IdrRetryGate &gate, IdrDebt &debt, uint64_t now_us,
                   const EncodedFrame &f, uint64_t t_capture_us, uint32_t seq) {
    loop.set_sender_busy(true);
    if (sender.try_submit(f, t_capture_us, seq)) {
        if (f.keyframe)
            debt.settle();
        else if (debt.owed() && gate.allow(now_us))
            loop.request_idr();
        return true;
    }
    debt.owe();
    loop.set_sender_busy(false);
    if (gate.allow(now_us))
        loop.request_idr();
    return false;
}

// Bounded restart policy for a FrameLoop that died on its own: up to kMaxAttempts rebuilds,
// kGapUs apart. A stream that lived longer than kStableUs before dying starts a fresh budget.
class RestartPolicy {
  public:
    static constexpr int kMaxAttempts = 3;
    static constexpr uint64_t kGapUs = 500'000;
    static constexpr uint64_t kStableUs = 10'000'000;

    // A successful (re)start arms the stable-run reset for the next death.
    void on_started(uint64_t now_us) {
        started_us_ = now_us;
        armed_ = true;
    }
    // Time at which the next rebuild should run, or nullopt when the budget is spent.
    std::optional<uint64_t> on_death(uint64_t now_us) {
        // The reset applies once per started run: a failed rebuild consumes budget and must not
        // re-trigger it, or a daemon whose rebuilds always fail would retry forever.
        if (armed_ && now_us - started_us_ >= kStableUs)
            attempts_ = 0;
        armed_ = false;
        if (attempts_ >= kMaxAttempts)
            return std::nullopt;
        ++attempts_;
        return now_us + kGapUs;
    }
    int attempts() const { return attempts_; }

  private:
    int attempts_ = 0;
    uint64_t started_us_ = 0;
    bool armed_ = false;
};

// Delay before the virtual output may be enabled again after streams that went wrong. Every enable
// / disable pair is a monitor hotplug for the desktop, and rapid toggling has already broken GNOME
// Shell once, while the tablet reconnects by itself as soon as a connection closes.
//  - Host-side failure (enable, vblank settle, build, capture loop restarts exhausted): the delay
//    grows from the first one (5, 10, 20, 40, then 60 s).
//  - Ended by the client: the user closing and reopening the app is ordinary and gets no delay
//    (only the output's own re-enable cooldown). A crash-looping client is caught from the 4th
//    consecutive stream shorter than kStableUs, with the same ladder.
// A stream of kStableUs or longer starts both counts over.
class StreamBackoff {
  public:
    static constexpr uint64_t kBaseUs = 5'000'000;
    static constexpr uint64_t kCapUs = 60'000'000;
    static constexpr uint64_t kStableUs = 30'000'000;
    static constexpr unsigned kFreeClientEnds = 3;

    // A connection that had enabled the output has been torn down. streamed_us is 0 when the
    // stream never started.
    void on_stream_end(uint64_t now_us, uint64_t streamed_us, bool host_failed) {
        const bool stable = streamed_us >= kStableUs;
        if (stable) {
            host_failures_ = 0;
            short_client_ends_ = 0;
        }
        unsigned step = 0; // position on the delay ladder; 0 = no delay
        strikes_ = 0;
        if (host_failed) {
            short_client_ends_ = 0;
            step = strikes_ = ++host_failures_;
        } else if (!stable && ++short_client_ends_ > kFreeClientEnds) {
            step = short_client_ends_ - kFreeClientEnds;
            strikes_ = short_client_ends_;
        }
        if (step == 0) {
            until_us_ = 0;
            return;
        }
        uint64_t delay = kBaseUs;
        for (unsigned i = 1; i < step && delay < kCapUs; ++i)
            delay *= 2;
        until_us_ = now_us + (delay < kCapUs ? delay : kCapUs);
    }
    // Time left during which the output must not be enabled.
    uint64_t remaining_us(uint64_t now_us) const {
        return until_us_ > now_us ? until_us_ - now_us : 0;
    }
    // Streams in a row behind the current delay (0 = no delay).
    unsigned strikes() const { return strikes_; }

  private:
    unsigned host_failures_ = 0, short_client_ends_ = 0, strikes_ = 0;
    uint64_t until_us_ = 0;
};

// An event tagged with the connection generation and the stream id inside that connection; a
// stopped older loop (or an older connection) must not affect the current one.
inline bool is_current(uint64_t ev_gen, uint64_t ev_stream, uint64_t cur_gen, uint64_t cur_stream) {
    return ev_gen == cur_gen && ev_stream == cur_stream;
}

// Pops and handles events ONE AT A TIME while the FSM is still in `state`: an event that follows
// a state change stays queued for the next state's step instead of being dropped.
template <class Pop, class Handle>
void process_events(const SessionFsm &fsm, SState state, Pop &&pop, Handle &&handle) {
    while (fsm.state() == state) {
        auto e = pop();
        if (!e)
            break;
        handle(*e);
    }
}

} // namespace maya
