#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "frame_pacer.hpp"

namespace maya {

// Host-side rate control for CQP encoding: picks the per-frame QP so that P-frames stay under
// the link profile cap and the sliding 1 s bit rate stays under the target.
struct RcConfig {
    double target_bps = 0;
    uint32_t p_cap_bytes = 0;
    uint32_t idr_cap_bytes = 2 * 1024 * 1024;
    uint32_t refine_cap_bytes = 1024 * 1024;
    uint8_t qp_min = 20, qp_max = 42, qp_refine = 19, qp_init = 26;
    uint32_t pixels = 2944 * 1840; // seeds the IDR size prior (filled by make_rc_config)
};

enum class LinkClass { Usb2, Usb3 };

// 480 -> Usb2, >= 5000 -> Usb3, anything else (unknown/0/negative) -> Usb2.
LinkClass link_class_from_speed(int mbps);

RcConfig make_rc_config(uint32_t w, uint32_t h, LinkClass link);

// Pure logic, no heap, no clock: all times are microseconds passed in by the caller.
class RateController {
  public:
    explicit RateController(RcConfig cfg);

    // damage_fraction is unused in v1 (reserved for S13).
    uint8_t next_qp(FrameKind kind, bool idr, double damage_fraction);
    // t_us: capture time (monotonic, microseconds); drives the sliding 1 s window.
    void on_encoded(FrameKind kind, bool idr, uint32_t bytes, uint8_t qp, uint64_t t_us);
    double predicted_bytes(uint8_t qp) const;     // Normal P model
    double predicted_idr_bytes(uint8_t qp) const; // IDR model
    double window_bps() const;                    // last 1 s

  private:
    static constexpr size_t kRing = 256; // covers 1 s at up to 144 fps with margin
    struct Sample {
        uint64_t t_us = 0;
        uint32_t bytes = 0;
    };

    RcConfig cfg_;
    double norm_ = 0;     // P-frame size normalised to QP 26
    double idr_norm_ = 0; // IDR size normalised to QP 26
    int rate_adj_ = 0;
    uint64_t last_adj_t_us_ = 0;
    double prev_adjust_bps_ = 0;
    bool floor_pending_ = false; // previous frame was Refinement/IDR
    bool have_normal_ = false;
    uint8_t last_normal_qp_ = 0;
    uint32_t last_p_bytes_ = 0;
    uint8_t last_p_qp_ = 0;
    std::array<Sample, kRing> ring_{};
    size_t head_ = 0; // next write slot
    size_t count_ = 0;
};

} // namespace maya
