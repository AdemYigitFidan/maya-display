#include <gtest/gtest.h>

#include <va/va.h>

#include "va_context.hpp"

namespace maya {
namespace {

VaRawAttribs g4_dump() {
    VaRawAttribs r{};
    r.has_hevc_enc = r.has_av1_enc = r.has_vpp = true;
    r.rate_control = VA_RC_CBR | VA_RC_VBR | VA_RC_CQP | VA_RC_QVBR;
    r.packed_headers = VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE |
                       VA_ENC_PACKED_HEADER_SLICE | VA_ENC_PACKED_HEADER_MISC |
                       VA_ENC_PACKED_HEADER_RAW_DATA;
    r.max_frame_size = 1;
    r.quality_range = 32;
    return r;
}

VaCaps full_caps() { return decode_va_caps(g4_dump()); }

TEST(VaCaps, DecodeCapsG4Dump) {
    const VaCaps c = full_caps();
    EXPECT_TRUE(c.hevc_enc);
    EXPECT_TRUE(c.av1_enc);
    EXPECT_TRUE(c.vpp);
    EXPECT_TRUE(c.cqp);
    EXPECT_TRUE(c.vbr);
    EXPECT_TRUE(c.packed_headers_seq);
    EXPECT_TRUE(c.packed_headers_slice);
    EXPECT_TRUE(c.max_frame_size);
    EXPECT_EQ(c.quality_range, 32u);
}

TEST(VaCaps, NotSupportedAttribIsFalse) {
    VaRawAttribs r{};
    r.rate_control = r.packed_headers = r.max_frame_size = r.quality_range = r.hevc_features =
        r.hevc_block_sizes = VA_ATTRIB_NOT_SUPPORTED;
    const VaCaps c = decode_va_caps(r);
    EXPECT_FALSE(c.cqp);
    EXPECT_FALSE(c.vbr);
    EXPECT_FALSE(c.packed_headers_seq);
    EXPECT_FALSE(c.packed_headers_slice);
    EXPECT_EQ(c.quality_range, 0u);
    EXPECT_FALSE(c.max_frame_size);
    EXPECT_EQ(c.hevc_features, 0u);
    EXPECT_EQ(c.hevc_block_sizes, 0u);
}

TEST(VaCaps, RequirementsNamesMissingCap) {
    EXPECT_TRUE(check_encode_requirements(full_caps()).ok());

    VaCaps c = full_caps();
    c.cqp = false;
    auto r = check_encode_requirements(c);
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.error().message.find("CQP"), std::string::npos);

    c = full_caps();
    c.packed_headers_slice = false;
    r = check_encode_requirements(c);
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.error().message.find("packed slice header"), std::string::npos);

    c = full_caps();
    c.hevc_enc = false;
    r = check_encode_requirements(c);
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.error().message.find("HEVC"), std::string::npos);

    c = full_caps();
    c.vpp = false;
    r = check_encode_requirements(c);
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.error().message.find("VideoProc"), std::string::npos);
}

} // namespace
} // namespace maya
