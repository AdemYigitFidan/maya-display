#include <gtest/gtest.h>

#include "cursor_math.hpp"

namespace maya {
namespace {

TEST(MapCursor, Corners) {
    const Rect r{1920, 0, 2944, 1840};
    const Size s{2944, 1840};
    auto a = map_cursor(1920, 0, r, s);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->x, 0);
    EXPECT_EQ(a->y, 0);
    auto b = map_cursor(4863, 1839, r, s);
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->x, 2943);
    EXPECT_EQ(b->y, 1839);
    EXPECT_FALSE(map_cursor(4864, 0, r, s).has_value());
    EXPECT_FALSE(map_cursor(1919, 10, r, s).has_value());
    EXPECT_FALSE(map_cursor(2000, 1840, r, s).has_value());
    EXPECT_FALSE(map_cursor(2000, -1, r, s).has_value());
}

TEST(MapCursor, ScaledModeIsLogical) {
    const Rect r{0, 0, 1472, 920};
    const Size logical{1472, 920};
    auto mid = map_cursor(736, 460, r, logical);
    ASSERT_TRUE(mid.has_value());
    EXPECT_EQ(mid->x, 736);
    EXPECT_EQ(mid->y, 460);
    auto last = map_cursor(1471, 919, r, logical);
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(last->x, 1471);
    EXPECT_EQ(last->y, 919);
    EXPECT_FALSE(map_cursor(1472, 0, r, logical).has_value());
}

TEST(MapCursor, NegativeAndOffsetOrigin) {
    const Rect r{1920, 100, 2944, 1840};
    const Size s{2944, 1840};
    EXPECT_FALSE(map_cursor(2000, 99, r, s).has_value());
    EXPECT_FALSE(map_cursor(-5, 150, r, s).has_value());
    EXPECT_TRUE(map_cursor(1920, 100, r, s).has_value());
}

TEST(MapCursor, ZeroLogicalIsRejected) {
    EXPECT_FALSE(map_cursor(0, 0, Rect{0, 0, 10, 10}, Size{0, 0}).has_value());
}

TEST(Unpremultiply, Cases) {
    EXPECT_EQ(unpremultiply_argb(0x80402010u), 0x80804020u);
    EXPECT_EQ(unpremultiply_argb(0x00123456u), 0u);
    EXPECT_EQ(unpremultiply_argb(0xFF112233u), 0xFF112233u);
    EXPECT_EQ(unpremultiply_argb(0x10FF0000u), 0x10FF0000u); // invalid (c > a): clamped to 255
}

TEST(ShapeHash, Stable) {
    const uint32_t a[] = {0xFF102030u};
    const uint32_t b[] = {0xFF102031u};
    EXPECT_EQ(shape_hash(1, 1, 0, 0, a), 0x22edcf80u);
    EXPECT_EQ(shape_hash(1, 1, 0, 0, b), 0x69109b71u);
    EXPECT_EQ(shape_hash(0, 0, 0, 0, {}), 0x9be17165u);
}

TEST(MotionCoalescer, Limits120Hz) {
    using Act = MotionCoalescer::Decision::Act;
    MotionCoalescer c;
    auto d = c.on_motion(0);
    EXPECT_EQ(d.act, Act::QueryNow);
    d = c.on_motion(3000);
    EXPECT_EQ(d.act, Act::ArmUntil);
    EXPECT_EQ(d.at_us, 8333u);
    EXPECT_EQ(c.on_motion(4000).act, Act::Nothing);
    EXPECT_EQ(c.on_timer(8333).act, Act::QueryNow);
}

TEST(MotionCoalescer, ThousandEventsPerSecond) {
    using Act = MotionCoalescer::Decision::Act;
    MotionCoalescer c;
    int queries = 0;
    uint64_t timer_at = 0;
    bool armed = false;
    for (uint64_t t = 0; t < 1000000; t += 1000) {
        if (armed && timer_at <= t) {
            armed = false;
            if (c.on_timer(timer_at).act == Act::QueryNow)
                ++queries;
        }
        auto d = c.on_motion(t);
        if (d.act == Act::QueryNow)
            ++queries;
        else if (d.act == Act::ArmUntil) {
            armed = true;
            timer_at = d.at_us;
        }
    }
    EXPECT_LE(queries, 121);
    EXPECT_GE(queries, 100);
}

} // namespace
} // namespace maya

TEST(ShapeHash, NeverReturnsTheNoShapeId) {
    EXPECT_EQ(maya::nonzero_shape_id(0), 1u);
    EXPECT_EQ(maya::nonzero_shape_id(0xdeadbeefu), 0xdeadbeefu);
}
