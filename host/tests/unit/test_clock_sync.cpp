#include <gtest/gtest.h>

#include "clock_sync.hpp"

using namespace maya;

TEST(NtpSample, FixedCase1) {
    SyncSample s = ntp_sample(1000, 5000, 5010, 1030);
    EXPECT_EQ(s.offset_us, 3990);
    EXPECT_EQ(s.rtt_us, 20);
}

TEST(NtpSample, FixedCase2NegativeOffset) {
    SyncSample s = ntp_sample(10'000'000, 8'000'500, 8'000'700, 10'001'200);
    EXPECT_EQ(s.offset_us, -2'000'000);
    EXPECT_EQ(s.rtt_us, 1000);
}

TEST(ClockSync, PicksLowestRttOfLast8) {
    ClockSync c;
    EXPECT_TRUE(c.add({10, 900}));
    EXPECT_TRUE(c.add({20, 100}));
    EXPECT_TRUE(c.add({30, 500}));
    EXPECT_TRUE(c.valid());
    EXPECT_EQ(c.offset_us(), 20);
    EXPECT_EQ(c.best_rtt_us(), 100);
    // 7 more high-RTT samples: the 100 sample is still inside the 8-window.
    for (int i = 0; i < 5; ++i)
        EXPECT_TRUE(c.add({100 + i, 800 + i}));
    EXPECT_EQ(c.offset_us(), 20);
    // 8 samples now held (3 + 5). Adding 8 more pushes everything old out.
    for (int i = 0; i < 8; ++i)
        EXPECT_TRUE(c.add({200 + i, 700 + i}));
    EXPECT_EQ(c.best_rtt_us(), 700);
    EXPECT_EQ(c.offset_us(), 200);
}

TEST(ClockSync, NewerWinsOnTie) {
    ClockSync c;
    c.add({1, 50});
    c.add({2, 50});
    EXPECT_EQ(c.offset_us(), 2);
}

TEST(ClockSync, RejectsOutliers) {
    ClockSync c;
    EXPECT_FALSE(c.add({0, -5}));
    EXPECT_FALSE(c.add({0, 2'000'000}));
    EXPECT_FALSE(c.valid());
    EXPECT_EQ(c.client_to_host(12345), 0u);
    EXPECT_TRUE(c.add({0, 1'000'000}));
    EXPECT_TRUE(c.valid());
}

TEST(ClockSync, ClientToHostHandlesNegativeAndPositiveOffset) {
    ClockSync c;
    c.add({2'000'000, 10});
    EXPECT_EQ(c.client_to_host(2'003'000), 3000u);
    ClockSync d;
    d.add({-2'000'000, 10});
    EXPECT_EQ(d.client_to_host(1000), 2'001'000u);
}

TEST(PingSchedule, BurstThenSteady) {
    PingSchedule p(0);
    EXPECT_TRUE(p.due(0));
    p.sent(0);
    EXPECT_FALSE(p.due(19'999));
    EXPECT_TRUE(p.due(20'000));
    uint64_t t = 20'000;
    for (uint32_t i = 1; i < 8; ++i) {
        EXPECT_TRUE(p.due(t));
        p.sent(t);
        t += (i + 1 < 8) ? 20'000 : 0;
    }
    EXPECT_EQ(p.count(), 8u);
    // t is the time of the 8th send.
    EXPECT_FALSE(p.due(t + 1'999'999));
    EXPECT_TRUE(p.due(t + 2'000'000));
}

TEST(ClockSync, RttBoundaries) {
    ClockSync c;
    EXPECT_FALSE(c.add({0, -1}));
    EXPECT_FALSE(c.add({0, ClockSync::kMaxRttUs + 1}));
    EXPECT_FALSE(c.valid());
    EXPECT_TRUE(c.add({0, ClockSync::kMaxRttUs}));
    EXPECT_TRUE(c.add({0, 0}));
    EXPECT_EQ(c.best_rtt_us(), 0);
}
