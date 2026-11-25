#include <gtest/gtest.h>

#include "log_throttle.hpp"

using maya::LogThrottle;
using Verdict = maya::LogThrottle::Verdict;

TEST(LogThrottle, FirstFailureLogs) {
    LogThrottle t;
    EXPECT_EQ(t.on_failure(5), Verdict::Log);
    EXPECT_EQ(t.suppressed(), 0u);
}

TEST(LogThrottle, SuppressesWithinOneSecond) {
    LogThrottle t;
    t.on_failure(1'000'000);
    EXPECT_EQ(t.on_failure(1'500'000), Verdict::Suppress);
    EXPECT_EQ(t.on_failure(1'999'999), Verdict::Suppress);
    EXPECT_EQ(t.suppressed(), 2u);
}

TEST(LogThrottle, LogsAgainAfterOneSecondWithCount) {
    LogThrottle t;
    t.on_failure(1'000'000);
    t.on_failure(1'100'000);
    t.on_failure(1'200'000);
    EXPECT_EQ(t.on_failure(2'000'000), Verdict::Log);
    EXPECT_EQ(t.suppressed(), 2u); // count since the previous line, read right after Log
    EXPECT_EQ(t.on_failure(2'100'000), Verdict::Suppress);
    EXPECT_EQ(t.suppressed(), 1u);
}

TEST(LogThrottle, RecoveryReportedOnce) {
    LogThrottle t;
    t.on_failure(0);
    EXPECT_TRUE(t.on_success());
    EXPECT_FALSE(t.on_success());
    EXPECT_EQ(t.on_failure(10), Verdict::Log); // new streak logs immediately
}

TEST(LogThrottle, SuccessWithoutFailureIsSilent) {
    LogThrottle t;
    EXPECT_FALSE(t.on_success());
}
