#include <gtest/gtest.h>
#include <xf86drm.h>

#include <cerrno>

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
