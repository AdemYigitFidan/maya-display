// Hardware tests for the encode path (label "hw"). HwVa only opens the render node:
// no virtual output, no CAP_SYS_ADMIN needed.
#include <gtest/gtest.h>

#include "drm_device.hpp"
#include "hw_common.hpp"
#include "va_context.hpp"

namespace maya {
namespace {

TEST(HwVa, OpenAndCaps) {
    auto dev = DrmDevice::open_amd_with_connector(hw::connector_name());
    ASSERT_TRUE(dev.ok()) << dev.error().message;
    const std::string node = dev.value().render_node_path();
    ASSERT_FALSE(node.empty());

    auto va = VaContext::open(node);
    ASSERT_TRUE(va.ok()) << va.error().message;
    const VaCaps &c = va.value().caps();
    std::printf("VA vendor: %s (VA-API %d.%d)\n", c.vendor.c_str(), c.va_major, c.va_minor);
    EXPECT_NE(va.value().display(), nullptr);
    EXPECT_TRUE(c.hevc_enc);
    EXPECT_TRUE(c.cqp);
    EXPECT_TRUE(c.vpp);
    EXPECT_TRUE(c.packed_headers_seq);
    EXPECT_TRUE(c.packed_headers_slice);
    EXPECT_EQ(c.quality_range, 32u);
    EXPECT_TRUE(check_encode_requirements(c).ok());
}

} // namespace
} // namespace maya
