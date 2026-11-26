#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "core/latency_window.hpp"
#include "maya_proto.h"

namespace maya::client {

// Last 32 per-frame timing samples. Single writer (push), any reader (snapshot). Lock-free;
// a sample being overwritten during snapshot may be torn (diagnostic data only).
class FrameSampleRing {
  public:
    void push(const MayaFrameSample &s) noexcept {
        uint32_t n = head_.load(std::memory_order_relaxed);
        Slot &d = slots_[n % MAYA_MAX_FRAME_SAMPLES];
        d.seq.store(s.seq, std::memory_order_relaxed);
        d.t_recv.store(s.t_recv_us, std::memory_order_relaxed);
        d.t_decoded.store(s.t_decoded_us, std::memory_order_relaxed);
        d.t_swap.store(s.t_swap_us, std::memory_order_relaxed);
        head_.store(n + 1, std::memory_order_release);
    }

    // Returns the number of samples written to out, oldest first.
    uint32_t snapshot(MayaFrameSample out[MAYA_MAX_FRAME_SAMPLES]) const noexcept {
        uint32_t head = head_.load(std::memory_order_acquire);
        uint32_t n = head < MAYA_MAX_FRAME_SAMPLES ? head : MAYA_MAX_FRAME_SAMPLES;
        for (uint32_t i = 0; i < n; ++i) {
            const Slot &s = slots_[(head - n + i) % MAYA_MAX_FRAME_SAMPLES];
            out[i].seq = s.seq.load(std::memory_order_relaxed);
            out[i].pad = 0;
            out[i].t_recv_us = s.t_recv.load(std::memory_order_relaxed);
            out[i].t_decoded_us = s.t_decoded.load(std::memory_order_relaxed);
            out[i].t_swap_us = s.t_swap.load(std::memory_order_relaxed);
        }
        return n;
    }

  private:
    struct Slot {
        std::atomic<uint32_t> seq{0};
        std::atomic<uint64_t> t_recv{0};
        std::atomic<uint64_t> t_decoded{0};
        std::atomic<uint64_t> t_swap{0};
    };
    std::array<Slot, MAYA_MAX_FRAME_SAMPLES> slots_{};
    std::atomic<uint32_t> head_{0};
};

// Per-sequence timestamps handed from the decoder thread to the render thread (seq & 63).
// `seq` is written before `t_recv` (release) by the decoder input path, so a reader that acquires
// t_recv sees the matching seq.
struct FrameTrace {
    std::atomic<uint32_t> seq{0};
    std::atomic<uint64_t> t_recv{0};
    // NDK output-callback time (true decode completion), stored by the decoder worker BEFORE it
    // releases/renders the buffer. The callback->worker hop is counted in render_us, not decode_us.
    std::atomic<uint64_t> t_decoded{0};
};

// True if the slot currently describes `seq` (it may have been reused by seq + 64).
inline bool trace_matches(const FrameTrace &t, uint32_t seq) noexcept {
    return t.t_recv.load(std::memory_order_acquire) != 0 && t.seq.load(std::memory_order_relaxed) == seq;
}

struct Stats {
    std::atomic<uint32_t> recv{0}, decoded{0}, rendered{0}, dropped{0};
    LatencyWindow decode_us, render_us, recv_swap_us;
    FrameSampleRing samples;
    FrameTrace trace[64];

    // Read-only; safe from any thread.
    void snapshot(MayaStats &out, uint32_t interval_ms) const noexcept {
        out = MayaStats{};
        out.interval_ms = interval_ms;
        out.frames_recv = recv.load(std::memory_order_relaxed);
        out.frames_decoded = decoded.load(std::memory_order_relaxed);
        out.frames_rendered = rendered.load(std::memory_order_relaxed);
        out.frames_dropped = dropped.load(std::memory_order_relaxed);
        out.decode_us_p50 = decode_us.p50();
        out.decode_us_p95 = decode_us.p95();
        out.render_us_p50 = render_us.p50();
        out.render_us_p95 = render_us.p95();
        out.n_samples = samples.snapshot(out.samples);
    }
};

} // namespace maya::client
