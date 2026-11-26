#include <gtest/gtest.h>

#include <va/va.h>

#include "va_dmabuf_converter.hpp"

namespace maya {
namespace {

constexpr uint32_t kXr24 = 0x34325258;

CapturedFrame native_frame() {
    CapturedFrame f{};
    f.fb_id = 443;
    f.dmabuf_fd = 7;
    f.width = 2944;
    f.height = 1840;
    f.fourcc = kXr24;
    f.modifier = 0x0200000010401b04ull;
    f.num_planes = 1;
    f.pitch[0] = 11776;
    f.offset[0] = 0;
    f.src = {0, 0, 2944, 1840};
    return f;
}

TEST(VaImport, FourccMapping) {
    EXPECT_EQ(va_fourcc_for_drm(0x34325258), VA_FOURCC_BGRX); // XR24
    EXPECT_EQ(va_fourcc_for_drm(0x34325241), VA_FOURCC_BGRA); // AR24
    EXPECT_EQ(va_fourcc_for_drm(0x34324258), VA_FOURCC_RGBX); // XB24
    EXPECT_EQ(va_fourcc_for_drm(0x34324241), VA_FOURCC_RGBA); // AB24
    EXPECT_EQ(va_fourcc_for_drm(0x3231564e), std::nullopt);   // NV12
}

TEST(VaImport, VppInputRangeIsAlwaysFull) {
    EXPECT_EQ(vpp_color_ranges(true).input, VA_SOURCE_RANGE_FULL);
    EXPECT_EQ(vpp_color_ranges(false).input, VA_SOURCE_RANGE_FULL);
    EXPECT_EQ(vpp_color_ranges(true).output, VA_SOURCE_RANGE_FULL);
    EXPECT_EQ(vpp_color_ranges(false).output, VA_SOURCE_RANGE_REDUCED);
}

TEST(VaImport, DescriptorFromNativeFrame) {
    VADRMPRIMESurfaceDescriptor d{};
    auto r = fill_prime2_descriptor(native_frame(), 21667840, d);
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(d.fourcc, static_cast<uint32_t>(VA_FOURCC_BGRX));
    EXPECT_EQ(d.width, 2944u);
    EXPECT_EQ(d.height, 1840u);
    EXPECT_EQ(d.num_objects, 1u);
    EXPECT_EQ(d.objects[0].fd, 7);
    EXPECT_EQ(d.objects[0].size, 21667840u);
    EXPECT_EQ(d.objects[0].drm_format_modifier, 0x0200000010401b04ull);
    EXPECT_EQ(d.num_layers, 1u);
    EXPECT_EQ(d.layers[0].drm_format, kXr24);
    EXPECT_EQ(d.layers[0].num_planes, 1u);
    EXPECT_EQ(d.layers[0].object_index[0], 0u);
    EXPECT_EQ(d.layers[0].offset[0], 0u);
    EXPECT_EQ(d.layers[0].pitch[0], 11776u);
}

TEST(VaImport, DescriptorRejectsMultiPlaneAndUnknownFormat) {
    VADRMPRIMESurfaceDescriptor d{};
    CapturedFrame f = native_frame();
    f.num_planes = 3;
    auto r = fill_prime2_descriptor(f, 21667840, d);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOTSUP);

    f = native_frame();
    f.fourcc = 0x3231564e; // NV12
    r = fill_prime2_descriptor(f, 21667840, d);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOTSUP);
}

} // namespace
} // namespace maya
