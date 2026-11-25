#include <gtest/gtest.h>

#include "frame_pacer.hpp"

using maya::FrameKind;
using maya::FramePacer;
using maya::PacerAction;
using maya::PacerState;

namespace {

constexpr uint64_t kVb = 16712; // ~59.8 Hz vblank period in microseconds
constexpr uint64_t kRefine = 150000;

struct Counts {
    int normal = 0, refinement = 0, idr = 0;
};

void tally(Counts &c, const PacerAction &a) {
    if (a.capture) {
        (*a.capture == FrameKind::Normal ? c.normal : c.refinement)++;
    }
    if (a.force_idr)
        c.idr++;
}

// Runs n vblanks starting at t0 (spaced kVb) and returns the aggregated counts.
Counts step(FramePacer &p, uint64_t t0, uint64_t n, bool changed) {
    Counts c;
    for (uint64_t i = 0; i < n; ++i)
        tally(c, p.on_vblank(t0 + i * kVb, changed));
    return c;
}

bool empty(const PacerAction &a) {
    return !a.arm_vblank && !a.disarm_vblank && !a.capture && !a.force_idr;
}

} // namespace

TEST(FramePacer, IdleProducesNoActions) {
    FramePacer p;
    EXPECT_TRUE(empty(p.on_vblank(1000, false)));
    EXPECT_TRUE(empty(p.on_vblank(2000, true)));
    EXPECT_TRUE(empty(p.on_sender_busy(true)));
    EXPECT_TRUE(empty(p.on_sender_busy(false)));
    EXPECT_EQ(p.state(), PacerState::Idle);
}

TEST(FramePacer, DamageActivatesAndArms) {
    FramePacer p;
    auto a = p.on_damage(1000);
    EXPECT_TRUE(a.arm_vblank);
    EXPECT_FALSE(a.capture);
    EXPECT_EQ(p.state(), PacerState::Active);
    EXPECT_TRUE(empty(p.on_damage(2000)));
}

TEST(FramePacer, SixtyChangesSixtyCaptures) {
    FramePacer p;
    p.on_damage(0);
    Counts c = step(p, 1000, 60, true);
    EXPECT_EQ(c.normal, 60);
    EXPECT_EQ(c.refinement, 0);
}

TEST(FramePacer, UnchangedVblankBeforeThresholdIsSilent) {
    FramePacer p;
    p.on_damage(0);
    uint64_t t0 = 1000;
    p.on_vblank(t0, true);
    EXPECT_TRUE(empty(p.on_vblank(t0 + kRefine - 1, false)));
    auto a = p.on_vblank(t0 + kRefine, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Refinement);
}

TEST(FramePacer, ExactlyOneRefinementThenIdle) {
    FramePacer p;
    p.on_damage(0);
    uint64_t t0 = 1000;
    p.on_vblank(t0, true);
    int refinements = 0;
    bool disarmed = false;
    for (uint64_t i = 1; i <= 100; ++i) {
        auto a = p.on_vblank(t0 + i * 10000, false);
        if (a.capture && *a.capture == FrameKind::Refinement) {
            refinements++;
            disarmed = a.disarm_vblank;
            EXPECT_EQ(p.state(), PacerState::Idle);
        } else if (refinements > 0) {
            EXPECT_TRUE(empty(a));
        }
    }
    EXPECT_EQ(refinements, 1);
    EXPECT_TRUE(disarmed);
    EXPECT_EQ(p.state(), PacerState::Idle);
}

TEST(FramePacer, ChangeResetsRefinementTimer) {
    FramePacer p;
    p.on_damage(0);
    uint64_t t0 = 1000;
    p.on_vblank(t0, true);
    uint64_t t1 = t0 + 140000;
    EXPECT_TRUE(empty(p.on_vblank(t0 + 100000, false)));
    p.on_vblank(t1, true);
    EXPECT_TRUE(empty(p.on_vblank(t0 + kRefine, false)));
    EXPECT_TRUE(empty(p.on_vblank(t1 + kRefine - 1, false)));
    auto a = p.on_vblank(t1 + kRefine, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Refinement);
}

TEST(FramePacer, DamageWhileActiveResetsRefinementTimer) {
    FramePacer p;
    p.on_damage(0);
    uint64_t t0 = 1000;
    p.on_vblank(t0, true);
    uint64_t td = t0 + 140000;
    EXPECT_TRUE(empty(p.on_damage(td)));
    EXPECT_TRUE(empty(p.on_vblank(t0 + kRefine, false)));
    EXPECT_TRUE(empty(p.on_vblank(td + kRefine - 1, false)));
    auto a = p.on_vblank(td + kRefine, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Refinement);
}

TEST(FramePacer, DamageAfterRefinementReactivates) {
    FramePacer p;
    p.on_damage(0);
    p.on_vblank(1000, true);
    p.on_vblank(1000 + kRefine, false);
    ASSERT_EQ(p.state(), PacerState::Idle);
    auto a = p.on_damage(500000);
    EXPECT_TRUE(a.arm_vblank);
    EXPECT_EQ(p.state(), PacerState::Active);
}

TEST(FramePacer, BusyCoalescesChanges) {
    FramePacer p;
    p.on_damage(0);
    p.on_sender_busy(true);
    Counts c = step(p, 1000, 5, true);
    EXPECT_EQ(c.normal, 0);
    EXPECT_TRUE(empty(p.on_sender_busy(false)));
    auto a = p.on_vblank(1000 + 6 * kVb, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(empty(p.on_vblank(1000 + 7 * kVb, false)));
}

TEST(FramePacer, BusyDefersRefinement) {
    FramePacer p;
    p.on_damage(0);
    uint64_t t0 = 1000;
    p.on_vblank(t0, true);
    p.on_sender_busy(true);
    EXPECT_TRUE(empty(p.on_vblank(t0 + kRefine + 1000, false)));
    p.on_sender_busy(false);
    auto a = p.on_vblank(t0 + kRefine + 2000, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Refinement);
}

TEST(FramePacer, BusyForeverNoCapture) {
    FramePacer p;
    p.on_damage(0);
    p.on_sender_busy(true);
    Counts c = step(p, 1000, 1000, true);
    EXPECT_EQ(c.normal + c.refinement, 0);
    EXPECT_EQ(p.state(), PacerState::Active);
}

TEST(FramePacer, IdrOnStaticScreenIdleSingleFrame) {
    FramePacer p;
    auto a = p.on_idr_requested();
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
    EXPECT_FALSE(a.arm_vblank);
    EXPECT_EQ(p.state(), PacerState::Idle);
    EXPECT_TRUE(empty(p.on_vblank(1000, false)));
    EXPECT_TRUE(empty(p.on_sender_busy(false)));
}

TEST(FramePacer, IdrWhileActiveWaitsForNextVblank) {
    FramePacer p;
    p.on_damage(0);
    p.on_vblank(1000, true);
    EXPECT_TRUE(empty(p.on_idr_requested()));
    auto a = p.on_vblank(1000 + kVb, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
    auto b = p.on_vblank(1000 + 2 * kVb, true);
    ASSERT_TRUE(b.capture);
    EXPECT_FALSE(b.force_idr);
}

TEST(FramePacer, IdrWhileBusyDeferred) {
    FramePacer p;
    p.on_sender_busy(true);
    EXPECT_TRUE(empty(p.on_idr_requested()));
    auto a = p.on_sender_busy(false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
}

TEST(FramePacer, ForceIdrOnChangedFrame) {
    FramePacer p;
    p.on_damage(0);
    p.on_idr_requested();
    auto a = p.on_vblank(1000, true);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
}

TEST(FramePacer, OlderVblankThanDamageIsNotRefinement) {
    FramePacer p;
    p.on_damage(1'000'000);
    EXPECT_TRUE(empty(p.on_vblank(999'000, false)));
    EXPECT_EQ(p.state(), PacerState::Active);
    auto a = p.on_vblank(1'000'000 + 150'000, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Refinement);
}

TEST(FramePacer, IdrOnStaticActiveThenSingleRefinement) {
    FramePacer p;
    p.on_damage(0);
    p.on_vblank(1000, true);
    p.on_idr_requested();
    auto a = p.on_vblank(1000 + kVb, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
    auto r = p.on_vblank(1000 + kRefine, false);
    ASSERT_TRUE(r.capture);
    EXPECT_EQ(*r.capture, FrameKind::Refinement);
    EXPECT_FALSE(r.force_idr);
    EXPECT_EQ(p.state(), PacerState::Idle);
    EXPECT_TRUE(empty(p.on_vblank(1000 + kRefine + kVb, false)));
}

TEST(FramePacer, IdleBusyIdrThenDamageThenUnbusy) {
    FramePacer p;
    p.on_sender_busy(true);
    EXPECT_TRUE(empty(p.on_idr_requested()));
    EXPECT_TRUE(p.on_damage(1000).arm_vblank);
    EXPECT_TRUE(empty(p.on_sender_busy(false)));
    auto a = p.on_vblank(1000 + kVb, false);
    ASSERT_TRUE(a.capture);
    EXPECT_EQ(*a.capture, FrameKind::Normal);
    EXPECT_TRUE(a.force_idr);
}

TEST(FramePacer, FailedIdrCaptureIsRetried) {
    FramePacer p;
    auto a = p.on_idr_requested();
    ASSERT_TRUE(a.capture);
    ASSERT_TRUE(a.force_idr);
    auto r = p.on_capture_failed(*a.capture, a.force_idr, 1000);
    EXPECT_TRUE(r.arm_vblank);
    EXPECT_EQ(p.state(), PacerState::Active);
    auto v = p.on_vblank(1000 + kVb, false);
    ASSERT_TRUE(v.capture);
    EXPECT_TRUE(v.force_idr);
}

TEST(FramePacer, FailedRefinementReturnsToActive) {
    FramePacer p;
    p.on_damage(0);
    auto a = p.on_vblank(kRefine + 1, false);
    ASSERT_TRUE(a.capture);
    ASSERT_EQ(*a.capture, FrameKind::Refinement);
    ASSERT_EQ(p.state(), PacerState::Idle);
    auto r = p.on_capture_failed(*a.capture, a.force_idr, kRefine + 1);
    EXPECT_TRUE(r.arm_vblank);
    EXPECT_EQ(p.state(), PacerState::Active);
    auto v = p.on_vblank(kRefine + 1 + kVb, false);
    ASSERT_TRUE(v.capture);
}

TEST(FramePacer, FailedNormalCaptureRetriesNextVblank) {
    FramePacer p;
    p.on_damage(0);
    auto a = p.on_vblank(kVb, true);
    ASSERT_TRUE(a.capture);
    auto r = p.on_capture_failed(*a.capture, a.force_idr, kVb);
    EXPECT_TRUE(empty(r));
    auto v = p.on_vblank(2 * kVb, false);
    ASSERT_TRUE(v.capture);
    EXPECT_EQ(*v.capture, FrameKind::Normal);
}
