#include <gtest/gtest.h>

#include "core/decoder_policy.hpp"

using namespace maya::client;
using Action = RecoveryPolicy::Action;

TEST(Recovery, StartupRequiresKeyframe) {
    RecoveryPolicy p;
    EXPECT_TRUE(p.need_key());
}

TEST(Recovery, FirstErrorFlushes) {
    RecoveryPolicy p;
    p.allow_au(true);
    ASSERT_FALSE(p.need_key());
    EXPECT_EQ(p.on_error(1'000'000, false), Action::Flush);
    EXPECT_TRUE(p.need_key());
}

TEST(Recovery, FatalRecreates) {
    RecoveryPolicy p;
    EXPECT_EQ(p.on_error(1'000'000, true), Action::Recreate);
    EXPECT_TRUE(p.need_key());
}

TEST(Recovery, ThreeErrorsIn2sEscalate) {
    RecoveryPolicy p;
    EXPECT_EQ(p.on_error(0, false), Action::Flush);
    EXPECT_EQ(p.on_error(500'000, false), Action::Flush);
    EXPECT_EQ(p.on_error(1'000'000, false), Action::Recreate);
    // Counter reset after escalation; more than 2 s later starts fresh.
    EXPECT_EQ(p.on_error(4'000'000, false), Action::Flush);
    EXPECT_EQ(p.on_error(4'100'000, false), Action::Flush);
    EXPECT_EQ(p.on_error(7'000'000, false), Action::Flush);
}

TEST(Recovery, IdrRequestRateLimited) {
    RecoveryPolicy p;
    p.allow_au(true); // need_key off so only the rate limit applies
    EXPECT_TRUE(p.should_request_idr(0));
    EXPECT_FALSE(p.should_request_idr(100'000));
    EXPECT_TRUE(p.should_request_idr(200'000));
}

TEST(Recovery, IdrReminderWhileWaitingKey) {
    RecoveryPolicy p;
    p.reset_for_start(MAYA_IDR_REASON_START);
    ASSERT_TRUE(p.need_key());
    EXPECT_TRUE(p.should_request_idr(0));
    EXPECT_FALSE(p.should_request_idr(500'000));
    EXPECT_TRUE(p.should_request_idr(1'000'000));
}

TEST(Recovery, StartRequestUsesGivenReason) {
    RecoveryPolicy p;
    p.reset_for_start(MAYA_IDR_REASON_CONFIG_CHANGE);
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_CONFIG_CHANGE));
    EXPECT_TRUE(p.should_request_idr(0)); // the first (and only) request of a clean start
    p.reset_for_start(MAYA_IDR_REASON_START);
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_START));
}

TEST(Recovery, ReminderKeepsStartReasonWithoutErrors) {
    RecoveryPolicy p;
    p.reset_for_start(MAYA_IDR_REASON_START);
    EXPECT_TRUE(p.should_request_idr(0));
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_START));
    EXPECT_FALSE(p.should_request_idr(900'000));
    EXPECT_TRUE(p.should_request_idr(1'000'000));
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_START));
}

TEST(Recovery, ErrorSwitchesToDecoderErrorReason) {
    RecoveryPolicy p;
    p.reset_for_start(MAYA_IDR_REASON_CONFIG_CHANGE);
    EXPECT_TRUE(p.should_request_idr(0));
    p.on_error(300'000, false);
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_DECODER_ERROR));
    // A new start resets it again.
    p.reset_for_start(MAYA_IDR_REASON_START);
    EXPECT_EQ(p.idr_reason(), static_cast<uint32_t>(MAYA_IDR_REASON_START));
}

TEST(Recovery, NeedKeyDiscardsUntilKeyframe) {
    RecoveryPolicy p;
    EXPECT_FALSE(p.allow_au(false));
    EXPECT_FALSE(p.allow_au(false));
    EXPECT_TRUE(p.allow_au(true));
    EXPECT_FALSE(p.need_key());
    EXPECT_TRUE(p.allow_au(false));
}

TEST(ColorRange, MapsToAndroidConstants) {
    EXPECT_EQ(android_color_range(1), 1);
    EXPECT_EQ(android_color_range(0), 2);
    EXPECT_EQ(android_color_range(9), 1);
}

TEST(Config, RebuildOnSizeCodecRangeChange) {
    MayaConfig a{};
    a.session_id = 1; a.codec_fourcc = 0x31637668; a.enc_w = 2944; a.enc_h = 1840;
    a.logical_w = 2944; a.logical_h = 1840; a.color_standard = 1; a.color_range = 1;
    MayaConfig b = a;
    EXPECT_FALSE(config_requires_rebuild(a, b));
    b.session_id = 2; b.logical_w = 1472; b.logical_h = 920; b.link_class = 1; b.scale_filter_hint = 2;
    EXPECT_FALSE(config_requires_rebuild(a, b));
    b = a; b.enc_w = 1472;
    EXPECT_TRUE(config_requires_rebuild(a, b));
    b = a; b.enc_h = 920;
    EXPECT_TRUE(config_requires_rebuild(a, b));
    b = a; b.codec_fourcc = 0x31307661;
    EXPECT_TRUE(config_requires_rebuild(a, b));
    b = a; b.color_range = 0;
    EXPECT_TRUE(config_requires_rebuild(a, b));
    b = a; b.color_standard = 2;
    EXPECT_TRUE(config_requires_rebuild(a, b));
}
