#include <gtest/gtest.h>
#include <xf86drm.h>

#include <cerrno>

#include "log_throttle.hpp"
#include "vblank_util.hpp"

using namespace maya;

TEST(VblankFlags, IndexZeroHasNoFlags) { EXPECT_EQ(vblank_type_flags(0), 0u); }

TEST(VblankFlags, IndexOneUsesSecondary) {
    EXPECT_EQ(vblank_type_flags(1), static_cast<unsigned>(DRM_VBLANK_SECONDARY));
}

TEST(VblankFlags, HigherIndexUsesHighCrtcBits) {
    EXPECT_EQ(vblank_type_flags(3),
              ((3u << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK));
}

TEST(VblankRetry, RetriesEbusyEvery50ms) {
    EXPECT_EQ(vblank_retry_delay_us(EBUSY, 0), std::optional<uint64_t>(50000));
    EXPECT_EQ(vblank_retry_delay_us(EBUSY, 1'999'999), std::optional<uint64_t>(50000));
    EXPECT_EQ(vblank_retry_delay_us(EBUSY, 2'000'000), std::optional<uint64_t>(50000));
}

TEST(VblankRetry, GivesUpAfterTwoSeconds) {
    EXPECT_EQ(vblank_retry_delay_us(EBUSY, 2'000'001), std::nullopt);
}

TEST(VblankRetry, OtherErrorsAreFatal) {
    EXPECT_EQ(vblank_retry_delay_us(EINVAL, 0), std::nullopt);
    EXPECT_EQ(vblank_retry_delay_us(ENODEV, 0), std::nullopt);
}

TEST(VblankWatchdog, NoActionBeforeTimeoutOrWhenNotPending) {
    VblankWatchdog w;
    EXPECT_EQ(w.check(1'000'000), VblankWatchdog::Action::None); // nothing pending
    w.on_armed(1'000'000);
    EXPECT_EQ(w.check(1'000'000 + VblankWatchdog::kTimeoutUs - 1), VblankWatchdog::Action::None);
    EXPECT_EQ(w.check(1'000'000 + VblankWatchdog::kTimeoutUs), VblankWatchdog::Action::Rearm);
    EXPECT_EQ(w.check(9'000'000), VblankWatchdog::Action::None); // cleared until re-armed
}

namespace {
// Number of on-time losses that use up the fatal budget.
constexpr unsigned kLossesToFail =
    static_cast<unsigned>(VblankWatchdog::kFatalUs / VblankWatchdog::kTimeoutUs);

// Loses `n` requests, each checked `age_us` after it was armed; returns the last action.
VblankWatchdog::Action lose(VblankWatchdog &w, uint64_t &t, unsigned n, uint64_t age_us) {
    auto a = VblankWatchdog::Action::None;
    for (unsigned i = 0; i < n; ++i) {
        w.on_armed(t);
        t += age_us;
        a = w.check(t);
    }
    return a;
}
} // namespace

TEST(VblankWatchdog, ALossCostsAtMostSixtyMilliseconds) {
    EXPECT_LE(VblankWatchdog::kTimeoutUs, 60'000u);
    VblankWatchdog w;
    EXPECT_EQ(w.remaining_us(0), std::nullopt);
    w.on_armed(1000);
    EXPECT_EQ(w.remaining_us(1000), VblankWatchdog::kTimeoutUs);
    EXPECT_EQ(w.remaining_us(1000 + VblankWatchdog::kTimeoutUs + 5), 0u);
}

TEST(VblankWatchdog, FatalAfterAboutOneSecondOfLostEvents) {
    VblankWatchdog w;
    uint64_t t = 0;
    EXPECT_EQ(lose(w, t, kLossesToFail - 1, VblankWatchdog::kTimeoutUs),
              VblankWatchdog::Action::Rearm);
    EXPECT_EQ(lose(w, t, 1, VblankWatchdog::kTimeoutUs), VblankWatchdog::Action::Fail);
    EXPECT_EQ(t, VblankWatchdog::kFatalUs);
}

TEST(VblankWatchdog, EventResetsTheBudget) {
    VblankWatchdog w;
    uint64_t t = 0;
    ASSERT_EQ(lose(w, t, kLossesToFail - 1, VblankWatchdog::kTimeoutUs),
              VblankWatchdog::Action::Rearm);
    w.on_armed(t);
    w.on_event(); // a delivered vblank: the streak starts over
    EXPECT_EQ(w.consecutive(), 0u);
    EXPECT_EQ(w.lost_us(), 0u);
    EXPECT_FALSE(w.pending());
    EXPECT_EQ(lose(w, t, 1, VblankWatchdog::kTimeoutUs), VblankWatchdog::Action::Rearm);
}

TEST(VblankWatchdog, AnIdleGapAloneIsNotFatal) {
    VblankWatchdog w;
    uint64_t t = 0;
    EXPECT_EQ(lose(w, t, 1, 60'000'000), VblankWatchdog::Action::Rearm);
    EXPECT_EQ(w.lost_us(), 2 * VblankWatchdog::kTimeoutUs);
}

TEST(PeriodicCount, ReportsTheFirstEventThenOncePerPeriod) {
    PeriodicCount c;
    EXPECT_EQ(c.add(1000), std::optional<uint64_t>(1));
    EXPECT_EQ(c.add(2000), std::nullopt);
    EXPECT_EQ(c.add(3000), std::nullopt);
    EXPECT_EQ(c.add(1000 + PeriodicCount::kPeriodUs), std::optional<uint64_t>(3));
}

TEST(VblankWatchdog, AbandonedRequestDoesNotTimeOut) {
    VblankWatchdog w;
    w.on_armed(0);
    w.on_abandoned();
    EXPECT_EQ(w.check(10 * VblankWatchdog::kTimeoutUs), VblankWatchdog::Action::None);
    EXPECT_EQ(w.consecutive(), 0u);
}

TEST(VblankSettle, InstantWaitsWithSameSeqNeverSettle) {
    VblankSettle s; // a dead pipe: returns at once with a frozen counter
    for (int i = 0; i < 20; ++i)
        EXPECT_FALSE(s.feed(1124079288u, 449));
}

TEST(VblankSettle, TwoConsecutiveLiveWaitsSettle) {
    VblankSettle s;
    EXPECT_FALSE(s.feed(100, 449)); // baseline, instant: not live
    EXPECT_FALSE(s.feed(101, 449)); // seq advanced: live #1
    EXPECT_TRUE(s.feed(102, 449));  // live #2
}

TEST(VblankSettle, SlowWaitIsLiveWithoutPreviousSample) {
    VblankSettle s;
    EXPECT_FALSE(s.feed(5, VblankSettle::kMinElapsedUs));
    EXPECT_TRUE(s.feed(5, VblankSettle::kMinElapsedUs));
}

TEST(VblankSettle, DeadWaitBreaksTheStreakAndResetStartsOver) {
    VblankSettle s;
    EXPECT_FALSE(s.feed(1, 5000));
    EXPECT_FALSE(s.feed(1, 100)); // same seq, instant: streak broken
    EXPECT_FALSE(s.feed(1, 5000));
    s.reset();
    EXPECT_FALSE(s.feed(7, 100)); // no baseline after reset
    EXPECT_FALSE(s.feed(8, 100));
    EXPECT_TRUE(s.feed(9, 100));
}

TEST(VblankWaiterArm, DecisionTable) {
    using D = maya::VblankArmDecision;
    const uint64_t to = VblankWatchdog::kTimeoutUs;
    EXPECT_EQ(maya::decide_waiter_arm(false, 0, 1, 0, 100), D::Arm);
    EXPECT_EQ(maya::decide_waiter_arm(true, 1, 1, 1000, 1000 + to - 1), D::Keep);
    EXPECT_EQ(maya::decide_waiter_arm(true, 1, 1, 1000, 1000 + to), D::Rearm); // lost: re-arm
    EXPECT_EQ(maya::decide_waiter_arm(true, 1, 2, 1000, 1001), D::Rearm);      // CRTC moved
    EXPECT_EQ(maya::decide_waiter_arm(true, 1, 1, 5000, 100), D::Keep);        // clock skew
}

TEST(VblankSettle, SpikeGCounterJumpSequence) {
    VblankSettle s;
    // Pre-modeset request abandoned and re-armed; deliveries then run 3-4 ms apart, the counter
    // having jumped (268437360 -> 352323440) across the modeset.
    EXPECT_FALSE(s.feed(352323440u, 400));
    EXPECT_FALSE(s.feed(352323441u, 400)); // advance: live #1
    EXPECT_TRUE(s.feed(352323442u, 400));  // live #2
}

TEST(VblankSettle, FrozenCounterAfterJumpStaysUnsettled) {
    VblankSettle s;
    EXPECT_FALSE(s.feed(268437360u, 450));
    for (int i = 0; i < 10; ++i)
        EXPECT_FALSE(s.feed(268437360u, 450));
}
