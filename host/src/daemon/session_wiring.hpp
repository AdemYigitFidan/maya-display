#pragma once
#include <cstdint>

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

} // namespace maya
