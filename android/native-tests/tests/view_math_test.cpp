#include <gtest/gtest.h>

#include <array>

#include "core/view_math.hpp"

using namespace maya::client;

TEST(AspectFit, SameAspectFillsDst) {
    Rect r = aspect_fit(2944, 1840, 2944, 1840);
    EXPECT_EQ(r.x, 0);
    EXPECT_EQ(r.y, 0);
    EXPECT_EQ(r.w, 2944);
    EXPECT_EQ(r.h, 1840);
}

TEST(AspectFit, Pillarbox) {
    Rect r = aspect_fit(1472, 920, 1920, 1080);
    EXPECT_EQ(r.x, 96);
    EXPECT_EQ(r.y, 0);
    EXPECT_EQ(r.w, 1728);
    EXPECT_EQ(r.h, 1080);
}

TEST(AspectFit, Letterbox) {
    Rect r = aspect_fit(1600, 1000, 1600, 1200);
    EXPECT_EQ(r.x, 0);
    EXPECT_EQ(r.y, 100);
    EXPECT_EQ(r.w, 1600);
    EXPECT_EQ(r.h, 1000);
}

TEST(AspectFit, IsOneToOne) {
    EXPECT_TRUE(is_one_to_one(2944, 1840, Rect{0, 0, 2944, 1840}));
    EXPECT_FALSE(is_one_to_one(1472, 920, Rect{96, 0, 1728, 1080}));
}

TEST(CropToUv, NoCrop) {
    Uv uv = crop_to_uv(0, 0, 2944, 1840, 2944, 1840);
    EXPECT_FLOAT_EQ(uv.u0, 0.0f);
    EXPECT_FLOAT_EQ(uv.v0, 0.0f);
    EXPECT_FLOAT_EQ(uv.u1, 1.0f);
    EXPECT_FLOAT_EQ(uv.v1, 1.0f);
}

TEST(CropToUv, InsetsHalfTexelOnInteriorEdges) {
    Uv uv = crop_to_uv(0, 0, 2208, 1380, 2240, 1392);
    EXPECT_FLOAT_EQ(uv.u0, 0.0f);
    EXPECT_FLOAT_EQ(uv.v0, 0.0f);
    EXPECT_FLOAT_EQ(uv.u1, (2208 - 0.5f) / 2240.0f);
    EXPECT_FLOAT_EQ(uv.v1, (1380 - 0.5f) / 1392.0f);
}

TEST(CursorRect, NativeScaleAndHotspot) {
    MayaCursorPos p{};
    p.x = 100;
    p.y = 200;
    p.visible = 1;
    Rect r = cursor_rect(p, 32, 32, 4, 4, 2944, 1840, Rect{0, 0, 2944, 1840});
    EXPECT_EQ(r.x, 96);
    EXPECT_EQ(r.y, 196);
    EXPECT_EQ(r.w, 32);
    EXPECT_EQ(r.h, 32);
}

TEST(CursorRect, ScaledByFit) {
    MayaCursorPos p{};
    p.x = 100;
    p.y = 200;
    p.visible = 1;
    Rect r = cursor_rect(p, 32, 32, 4, 4, 2944, 1840, Rect{0, 0, 1472, 920});
    EXPECT_EQ(r.x, 48);
    EXPECT_EQ(r.y, 98);
    EXPECT_EQ(r.w, 16);
    EXPECT_EQ(r.h, 16);
}

TEST(CursorRect, InvisibleIsEmpty) {
    MayaCursorPos p{};
    p.x = 100;
    p.y = 200;
    p.visible = 0;
    Rect r = cursor_rect(p, 32, 32, 4, 4, 2944, 1840, Rect{0, 0, 2944, 1840});
    EXPECT_EQ(r.x, 0);
    EXPECT_EQ(r.y, 0);
    EXPECT_EQ(r.w, 0);
    EXPECT_EQ(r.h, 0);
}

TEST(CursorSprite, ArgbToRgba) {
    std::array<uint8_t, 4> argb{0x10, 0x20, 0x30, 0x40};
    std::array<uint8_t, 4> rgba{};
    argb_to_rgba(argb, rgba);
    EXPECT_EQ(rgba[0], 0x30);
    EXPECT_EQ(rgba[1], 0x20);
    EXPECT_EQ(rgba[2], 0x10);
    EXPECT_EQ(rgba[3], 0x40);
}

TEST(CropToUv, NoInsetWhenNearest) {
    Uv uv = crop_to_uv(0, 0, 2208, 1380, 2240, 1392, false);
    EXPECT_FLOAT_EQ(uv.u0, 0.0f);
    EXPECT_FLOAT_EQ(uv.v0, 0.0f);
    EXPECT_FLOAT_EQ(uv.u1, 2208.0f / 2240.0f);
    EXPECT_FLOAT_EQ(uv.v1, 1380.0f / 1392.0f);
    Uv in = crop_to_uv(8, 4, 2208, 1380, 2240, 1392, false);
    EXPECT_FLOAT_EQ(in.u0, 8.0f / 2240.0f);
    EXPECT_FLOAT_EQ(in.v0, 4.0f / 1392.0f);
}
