#pragma once
#include <cstdint>
#include <optional>

#include "encoder.hpp"
#include "session_state.hpp"

namespace maya {

// K-14 submit step of the encode callback (capture thread). `loop` needs set_sender_busy(bool) and
// request_idr(); `sender` needs try_submit(frame, t_capture_us, seq) -> bool.
//
// The loop is told "sender busy" BEFORE the submit so that it never produces a second frame while
// this one is in flight; on a reject the flag is cleared again and, because the frame was
// encoded but not delivered (the reference chain is broken), an IDR is requested through the R8
// gate. The gate is not thread-safe: capture thread only.
// Returns true when the frame was accepted by the sender.
template <class Loop, class Sender>
bool submit_or_idr(Loop &loop, Sender &sender, IdrRetryGate &gate, uint64_t now_us,
                   const EncodedFrame &f, uint64_t t_capture_us, uint32_t seq) {
    loop.set_sender_busy(true);
    if (sender.try_submit(f, t_capture_us, seq))
        return true;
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
