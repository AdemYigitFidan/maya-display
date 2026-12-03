#include "rate_controller.hpp"

#include <algorithm>
#include <cmath>

namespace maya {
namespace {

constexpr uint32_t kNativePixels = 2944u * 1840u;
constexpr double kIdrBytesPerPixelPrior = 0.05; // at QP 26 (measured 0.0325)
constexpr uint64_t kWindowUs = 1000000;
constexpr uint64_t kAdjustIntervalUs = 100000;

double scale_to_qp26(double bytes, uint8_t qp) {
    return bytes * std::exp2((static_cast<double>(qp) - 26.0) / 6.0);
}
double from_qp26(double norm, uint8_t qp) {
    return norm * std::exp2((26.0 - static_cast<double>(qp)) / 6.0);
}
// Fast attack, slow release.
double update_model(double norm, double sample) {
    return std::max(sample, norm * 0.75 + sample * 0.25);
}

} // namespace

LinkClass link_class_from_speed(int mbps) {
    return mbps >= 5000 ? LinkClass::Usb3 : LinkClass::Usb2;
}

RcConfig make_rc_config(uint32_t w, uint32_t h, LinkClass link) {
    RcConfig c;
    c.pixels = w * h;
    const double ratio = static_cast<double>(c.pixels) / static_cast<double>(kNativePixels);
    if (link == LinkClass::Usb3) {
        c.target_bps = std::max(20e6, 40e6 * ratio);
        c.p_cap_bytes = static_cast<uint32_t>(std::lround(std::max(128000.0, 256000.0 * ratio)));
    } else {
        c.target_bps = std::max(10e6, 20e6 * ratio);
        c.p_cap_bytes = static_cast<uint32_t>(std::lround(std::max(49152.0, 98304.0 * ratio)));
        c.idr_cap_bytes = 384 * 1024;
        c.refine_cap_bytes = 192 * 1024;
    }
    return c;
}

RateController::RateController(RcConfig cfg)
    : cfg_(cfg), idr_norm_(kIdrBytesPerPixelPrior * static_cast<double>(cfg.pixels)) {}

double RateController::predicted_bytes(uint8_t qp) const { return from_qp26(norm_, qp); }

double RateController::predicted_idr_bytes(uint8_t qp) const { return from_qp26(idr_norm_, qp); }

double RateController::window_bps() const {
    if (count_ == 0)
        return 0.0;
    const uint64_t last_t = ring_[(head_ + kRing - 1) % kRing].t_us;
    uint64_t sum = 0;
    for (size_t i = 0; i < count_; ++i) {
        const Sample &s = ring_[(head_ + kRing - 1 - i) % kRing];
        if (s.t_us + kWindowUs <= last_t)
            break; // older samples are older still
        sum += s.bytes;
    }
    return static_cast<double>(sum) * 8.0;
}

uint8_t RateController::next_qp(FrameKind kind, bool idr, double /*damage_fraction*/) {
    if (idr) {
        for (int q = cfg_.qp_init; q < cfg_.qp_max; ++q) {
            if (predicted_idr_bytes(static_cast<uint8_t>(q)) <=
                static_cast<double>(cfg_.idr_cap_bytes)) {
                return static_cast<uint8_t>(q);
            }
        }
        return cfg_.qp_max;
    }
    if (kind == FrameKind::Refinement)
        return cfg_.qp_refine;

    int q_model = cfg_.qp_max;
    for (int q = cfg_.qp_min; q <= cfg_.qp_max; ++q) {
        if (predicted_bytes(static_cast<uint8_t>(q)) <= static_cast<double>(cfg_.p_cap_bytes)) {
            q_model = q;
            break;
        }
    }
    int q = std::max(q_model, cfg_.qp_min + rate_adj_);
    if (last_p_bytes_ > cfg_.p_cap_bytes)
        q = std::max(q, last_p_qp_ + 2);
    if (floor_pending_)
        q = std::max(q, static_cast<int>(cfg_.qp_init));
    if (have_normal_)
        q = std::max(q, last_normal_qp_ - 1);
    return static_cast<uint8_t>(std::clamp<int>(q, cfg_.qp_min, cfg_.qp_max));
}

void RateController::on_encoded(FrameKind kind, bool idr, uint32_t bytes, uint8_t qp,
                                uint64_t t_us) {
    // Gap reset (controller ruling, fix round 1): after >1 s without frames the 1 s window and
    // the integrator are stale; drop the bitrate term and re-arm the qp_init floor.
    // Timestamps come from mixed sources (kernel vblank vs now_us()), so t_us may be slightly
    // older than the newest ring entry: clamp to keep the ring monotonic and every unsigned
    // time subtraction below underflow-free.
    if (count_ > 0) {
        const uint64_t last_t = ring_[(head_ + kRing - 1) % kRing].t_us;
        t_us = std::max(t_us, last_t);
        if (t_us - last_t > kWindowUs) {
            rate_adj_ = 0;
            prev_adjust_bps_ = 0;
            floor_pending_ = true;
        }
    }
    ring_[head_] = Sample{t_us, bytes};
    head_ = (head_ + 1) % kRing;
    count_ = std::min(count_ + 1, kRing);

    if (idr) {
        idr_norm_ = update_model(idr_norm_, scale_to_qp26(static_cast<double>(bytes), qp));
        floor_pending_ = true;
    } else if (kind == FrameKind::Refinement) {
        floor_pending_ = true;
    } else {
        norm_ = update_model(norm_, scale_to_qp26(static_cast<double>(bytes), qp));
        floor_pending_ = false;
        have_normal_ = true;
        last_normal_qp_ = qp;
        last_p_bytes_ = bytes;
        last_p_qp_ = qp;
    }

    // Bitrate term (controller ruling, fix round 1; replaces the plan's "+1 per Normal frame"):
    // the 1 s window reacts ~1 s late, so a per-frame step winds the integrator up and causes a
    // QP limit cycle. rate_adj_ therefore moves by at most +-1 per 100 ms of frame time; the
    // per-frame fast path is the P-cap rule in next_qp().
    if (kind == FrameKind::Normal && t_us >= last_adj_t_us_ &&
        t_us - last_adj_t_us_ >= kAdjustIntervalUs) {
        const double bps = window_bps();
        // Anti-windup: do not tighten further while the window is falling and within 5% of target.
        const bool falling = bps < prev_adjust_bps_ && bps < 1.05 * cfg_.target_bps;
        prev_adjust_bps_ = bps;
        if (bps > cfg_.target_bps && !falling) {
            rate_adj_ = std::min(rate_adj_ + 1, static_cast<int>(cfg_.qp_max - cfg_.qp_min));
            last_adj_t_us_ = t_us;
        } else if (bps < 0.7 * cfg_.target_bps && rate_adj_ > 0) {
            --rate_adj_;
            last_adj_t_us_ = t_us;
        }
    }
}

} // namespace maya
