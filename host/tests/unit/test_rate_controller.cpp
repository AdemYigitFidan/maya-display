#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "rate_controller.hpp"

namespace maya {
namespace {

constexpr uint64_t kStepUs = 16667;

RcConfig usb2_native() { return make_rc_config(2944, 1840, LinkClass::Usb2); }

// Feeds one frame into the controller and advances the time axis.
struct Feeder {
    RateController rc;
    uint64_t t = 0;
    explicit Feeder(const RcConfig &c) : rc(c) {}
    uint8_t normal(uint32_t bytes) {
        const uint8_t qp = rc.next_qp(FrameKind::Normal, false, 1.0);
        t += kStepUs;
        rc.on_encoded(FrameKind::Normal, false, bytes, qp, t);
        return qp;
    }
};

TEST(LinkClassFromSpeed, Mapping) {
    EXPECT_EQ(link_class_from_speed(480), LinkClass::Usb2);
    EXPECT_EQ(link_class_from_speed(5000), LinkClass::Usb3);
    EXPECT_EQ(link_class_from_speed(10000), LinkClass::Usb3);
    EXPECT_EQ(link_class_from_speed(20000), LinkClass::Usb3);
    for (int s : {0, -1, 12, 1500, 4999}) {
        EXPECT_EQ(link_class_from_speed(s), LinkClass::Usb2) << s;
    }
}

TEST(RcConfigUsb3, Profiles) {
    struct Row {
        uint32_t w, h;
        double bps;
        uint32_t cap;
    };
    const Row rows[] = {{2944, 1840, 40e6, 256000},
                        {1472, 920, 20e6, 128000},
                        {2208, 1380, 22.5e6, 144000},
                        {1960, 1224, 20e6, 128000}};
    for (const Row &r : rows) {
        const RcConfig c = make_rc_config(r.w, r.h, LinkClass::Usb3);
        EXPECT_DOUBLE_EQ(c.target_bps, r.bps) << r.w;
        EXPECT_EQ(c.p_cap_bytes, r.cap) << r.w;
        EXPECT_EQ(c.idr_cap_bytes, 2u * 1024 * 1024);
        EXPECT_EQ(c.refine_cap_bytes, 1024u * 1024);
        EXPECT_EQ(c.pixels, r.w * r.h);
    }
    const RcConfig cand = make_rc_config(2352, 1472, LinkClass::Usb3);
    EXPECT_NEAR(cand.target_bps, 25.565e6, 1e3);
    EXPECT_EQ(cand.p_cap_bytes, 163617u);
}

TEST(RcConfigUsb2, Profiles) {
    struct Row {
        uint32_t w, h;
        double bps;
        uint32_t cap;
    };
    const Row rows[] = {{2944, 1840, 20e6, 98304},
                        {2208, 1380, 11.25e6, 55296},
                        {1960, 1224, 10e6, 49152},
                        {1472, 920, 10e6, 49152}};
    for (const Row &r : rows) {
        const RcConfig c = make_rc_config(r.w, r.h, LinkClass::Usb2);
        EXPECT_DOUBLE_EQ(c.target_bps, r.bps) << r.w;
        EXPECT_EQ(c.p_cap_bytes, r.cap) << r.w;
        EXPECT_EQ(c.idr_cap_bytes, 393216u);
        EXPECT_EQ(c.refine_cap_bytes, 196608u);
        EXPECT_EQ(c.pixels, r.w * r.h);
    }
    const RcConfig cand = make_rc_config(2352, 1472, LinkClass::Usb2);
    EXPECT_NEAR(cand.target_bps, 12.783e6, 1e3);
    EXPECT_EQ(cand.p_cap_bytes, 62829u);
}

TEST(RateController, SmallFramesDescendToQpMin) {
    Feeder f(usb2_native());
    // Start from a raised QP: a big frame first.
    f.normal(98304 * 2);
    int prev = 255;
    int at_min_after = -1;
    for (int i = 0; i < 30; ++i) {
        const int qp = f.normal(1000);
        EXPECT_GE(qp, 20);
        if (prev != 255) {
            EXPECT_LE(qp, prev);
            EXPECT_LE(prev - qp, 1);
        }
        if (qp == 20 && at_min_after < 0)
            at_min_after = i;
        prev = qp;
    }
    EXPECT_EQ(prev, 20);
    EXPECT_GE(at_min_after, 0);
}

TEST(RateController, OneBigFrameRaisesQpAndPredictionFitsCap) {
    const RcConfig cfg = usb2_native();
    Feeder f(cfg);
    for (int i = 0; i < 20; ++i)
        f.normal(1000);
    const uint8_t last = f.rc.next_qp(FrameKind::Normal, false, 1.0);
    EXPECT_EQ(last, 20);
    f.t += kStepUs;
    f.rc.on_encoded(FrameKind::Normal, false, 3 * cfg.p_cap_bytes, last, f.t);
    const uint8_t next = f.rc.next_qp(FrameKind::Normal, false, 1.0);
    EXPECT_GE(next, 22);
    EXPECT_GE(next, last + 2);
    EXPECT_LE(f.rc.predicted_bytes(next), static_cast<double>(cfg.p_cap_bytes));
}

TEST(RateController, QpAlwaysWithinBounds) {
    const RcConfig cfg = usb2_native();
    RateController rc(cfg);
    std::mt19937 rng(12345);
    std::uniform_int_distribution<uint32_t> size(100, 600000);
    std::uniform_int_distribution<int> kind(0, 3);
    uint64_t t = 0;
    for (int i = 0; i < 5000; ++i) {
        const int k = kind(rng);
        const FrameKind fk = (k == 0) ? FrameKind::Refinement : FrameKind::Normal;
        const bool idr = (k == 1);
        const uint8_t qp = rc.next_qp(fk, idr, 0.5);
        if (fk == FrameKind::Normal) {
            EXPECT_GE(qp, 20);
            EXPECT_LE(qp, 42);
        }
        t += kStepUs;
        rc.on_encoded(fk, idr, size(rng), qp, t);
    }
}

TEST(RateController, RefinementAlways19) {
    Feeder f(usb2_native());
    for (int i = 0; i < 10; ++i)
        f.normal(300000);
    const double before = f.rc.predicted_bytes(26);
    EXPECT_EQ(f.rc.next_qp(FrameKind::Refinement, false, 1.0), 19);
    f.t += kStepUs;
    f.rc.on_encoded(FrameKind::Refinement, false, 900000, 19, f.t);
    EXPECT_EQ(f.rc.predicted_bytes(26), before);
    EXPECT_EQ(f.rc.next_qp(FrameKind::Refinement, false, 0.0), 19);
}

TEST(RateController, IdrDoesNotUpdatePModel) {
    Feeder f(usb2_native());
    for (int i = 0; i < 5; ++i)
        f.normal(20000);
    const double before = f.rc.predicted_bytes(26);
    f.t += kStepUs;
    f.rc.on_encoded(FrameKind::Normal, true, 600000, 26, f.t);
    EXPECT_EQ(f.rc.predicted_bytes(26), before);
}

TEST(RateController, IdrQpHigherOnUsb2) {
    const RcConfig c2 = make_rc_config(2944, 1840, LinkClass::Usb2);
    const RcConfig c3 = make_rc_config(2944, 1840, LinkClass::Usb3);
    RateController r2(c2), r3(c3);
    r2.on_encoded(FrameKind::Normal, true, 600000, 26, kStepUs);
    r3.on_encoded(FrameKind::Normal, true, 600000, 26, kStepUs);
    const uint8_t q2 = r2.next_qp(FrameKind::Normal, true, 1.0);
    const uint8_t q3 = r3.next_qp(FrameKind::Normal, true, 1.0);
    EXPECT_GE(q2, 29);
    EXPECT_LE(r2.predicted_idr_bytes(q2), static_cast<double>(c2.idr_cap_bytes));
    EXPECT_EQ(q3, 26);
    EXPECT_GT(q2, q3);
}

TEST(RateController, FirstIdrUsesInitQp) {
    RateController rc(usb2_native());
    EXPECT_EQ(rc.next_qp(FrameKind::Normal, true, 1.0), 26);
}

TEST(RateController, QpFloorAfterRefinementAndIdr) {
    for (int variant = 0; variant < 2; ++variant) {
        Feeder f(usb2_native());
        for (int i = 0; i < 10; ++i)
            f.normal(1000);
        EXPECT_EQ(f.rc.next_qp(FrameKind::Normal, false, 1.0), 20);
        f.t += kStepUs;
        if (variant == 0) {
            f.rc.on_encoded(FrameKind::Refinement, false, 50000, 19, f.t);
        } else {
            f.rc.on_encoded(FrameKind::Normal, true, 50000, 26, f.t);
        }
        int prev = f.normal(1000);
        EXPECT_GE(prev, 26) << variant;
        for (int i = 0; i < 10; ++i) {
            const int qp = f.normal(1000);
            EXPECT_EQ(qp, std::max(20, prev - 1)) << variant << " " << i;
            prev = qp;
        }
    }
}

TEST(RateController, RateOverBudgetRaisesQp) {
    const RcConfig cfg = usb2_native();
    Feeder f(cfg);
    const uint8_t start = f.rc.next_qp(FrameKind::Normal, false, 1.0);
    const uint32_t over = static_cast<uint32_t>(2.0 * cfg.target_bps / 8.0 / 60.0);
    ASSERT_LT(over, cfg.p_cap_bytes);
    for (int i = 0; i < 60; ++i)
        f.normal(over);
    EXPECT_GT(f.rc.window_bps(), cfg.target_bps);
    const uint8_t after = f.rc.next_qp(FrameKind::Normal, false, 1.0);
    EXPECT_GE(after, start + 1);

    const uint32_t half = static_cast<uint32_t>(0.5 * cfg.target_bps / 8.0 / 60.0);
    uint8_t q = after;
    for (int i = 0; i < 120; ++i)
        q = f.normal(half);
    EXPECT_LT(q, after);
}

TEST(RateController, ConstantDemandSettles) {
    const RcConfig cfg = usb2_native();
    RateController rc(cfg);
    const double demand = 60000.0; // bytes per frame at QP 26 (28.8 Mbps at 60 fps)
    std::vector<int> qps;
    std::vector<double> bps;
    uint64_t t = 0;
    for (int i = 0; i < 600; ++i) {
        const uint8_t qp = rc.next_qp(FrameKind::Normal, false, 1.0);
        const double b = demand * std::exp2((26.0 - qp) / 6.0);
        t += kStepUs;
        rc.on_encoded(FrameKind::Normal, false, static_cast<uint32_t>(b), qp, t);
        qps.push_back(qp);
        bps.push_back(rc.window_bps());
    }
    int lo = 99, hi = 0;
    std::string trace;
    for (size_t i = 180; i < qps.size(); ++i) {
        lo = std::min(lo, qps[i]);
        hi = std::max(hi, qps[i]);
        EXPECT_LE(bps[i], 1.1 * cfg.target_bps) << i;
        if (i % 30 == 0)
            trace += std::to_string(qps[i]) + " ";
    }
    RecordProperty("settled_qp_trace", trace);
    EXPECT_LE(hi - lo, 4) << trace;
}

TEST(RateController, GapResetsRateAdjust) {
    const RcConfig cfg = usb2_native();
    Feeder f(cfg);
    const uint32_t over = static_cast<uint32_t>(2.0 * cfg.target_bps / 8.0 / 60.0);
    for (int i = 0; i < 120; ++i)
        f.normal(over);
    // Idle for 5 s, then one small frame: stale integrator must be gone.
    f.t += 5000000;
    f.rc.on_encoded(FrameKind::Normal, false, 1000, 26, f.t);
    f.t += kStepUs;
    f.rc.on_encoded(FrameKind::Normal, false, 1000, 26, f.t);
    // Floor armed by the gap: first next_qp >= qp_init, then it descends 1 per frame.
    int prev = f.normal(1000);
    EXPECT_GE(prev, 26);
    for (int i = 0; i < 12; ++i) {
        const int qp = f.normal(1000);
        EXPECT_EQ(qp, std::max(20, prev - 1));
        prev = qp;
    }
    EXPECT_EQ(prev, 20);
}

TEST(RateController, NonMonotonicTimestampsNoGapReset) {
    const RcConfig cfg = usb2_native();
    Feeder f(cfg);
    const uint32_t over = static_cast<uint32_t>(2.0 * cfg.target_bps / 8.0 / 60.0);
    for (int i = 0; i < 90; ++i)
        f.normal(over);
    const uint8_t qp_before = f.rc.next_qp(FrameKind::Normal, false, 1.0);
    ASSERT_GE(qp_before, 22); // integrator has raised QP above the floor
    // A kernel vblank timestamp slightly older than the last ring entry (mixed time sources).
    f.rc.on_encoded(FrameKind::Normal, false, over, qp_before, f.t - 1000);
    // Later frames at the normal cadence (< 100 ms, no integrator step of their own): with a
    // false gap reset the QP would descend ~1 per frame; without it the integrator holds it.
    uint8_t qp = qp_before;
    for (int i = 1; i <= 5; ++i) {
        qp = f.rc.next_qp(FrameKind::Normal, false, 1.0);
        f.rc.on_encoded(FrameKind::Normal, false, over, qp, f.t + static_cast<uint64_t>(i) * 1000);
    }
    EXPECT_GE(qp, qp_before - 1) << "false gap reset dropped the integrator";
}

TEST(RateController, CapRuleRaisesAtLeastTwo) {
    const RcConfig cfg = usb2_native();
    RateController rc(cfg);
    // Just over the cap at QP 20: the model alone would give 21, the cap rule 22.
    rc.on_encoded(FrameKind::Normal, false, cfg.p_cap_bytes + 1, 20, kStepUs);
    EXPECT_EQ(rc.next_qp(FrameKind::Normal, false, 1.0), 22);
}

TEST(RateController, ZeroByteFramesSafe) {
    Feeder f(usb2_native());
    for (int i = 0; i < 100; ++i) {
        const uint8_t qp = f.normal(0);
        EXPECT_GE(qp, 20);
        EXPECT_LE(qp, 42);
    }
    EXPECT_EQ(f.rc.window_bps(), 0.0);
    EXPECT_EQ(f.rc.predicted_bytes(26), 0.0);
}

TEST(RateController, WindowIsTimeBased) {
    RateController rc(usb2_native());
    for (int i = 0; i < 5; ++i) {
        rc.on_encoded(FrameKind::Normal, false, 1000, 26,
                      static_cast<uint64_t>(i + 1) * uint64_t{1000000});
    }
    // Only the last frame lies in the final second window (t > last - 1 s).
    EXPECT_DOUBLE_EQ(rc.window_bps(), 1000.0 * 8.0);
}

} // namespace
} // namespace maya
