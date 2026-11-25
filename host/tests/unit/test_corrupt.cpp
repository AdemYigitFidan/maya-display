#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

#include "annexb.hpp"
#include "corrupt.hpp"

using maya::tools::corrupt_au;
using maya::tools::CorruptKind;

namespace {

using Bytes = std::vector<uint8_t>;

Bytes read_clip() {
    std::ifstream f(std::string(MAYA_TEST_DATA_DIR) + "/short_1472x920.hevc", std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

Bytes au_bytes(const Bytes &clip, const maya::tools::AccessUnit &au) {
    return Bytes(clip.begin() + static_cast<std::ptrdiff_t>(au.offset),
                 clip.begin() + static_cast<std::ptrdiff_t>(au.offset + au.size));
}

// First non-IRAP AU of the clip.
Bytes first_p_au() {
    const Bytes clip = read_clip();
    for (const auto &au : maya::tools::split_aus_hevc(clip))
        if (!au.irap)
            return au_bytes(clip, au);
    return {};
}

// Offset of the first VCL NAL's header (just after the start code).
std::size_t vcl_header_offset(const Bytes &au) {
    for (const auto &n : maya::tools::split_nals_hevc(au))
        if (n.type < 32)
            return n.offset + (au[n.offset + 2] == 1 ? 3 : 4);
    return 0;
}

void add_nal(Bytes &out, uint8_t type, std::size_t payload) {
    out.insert(out.end(), {0, 0, 0, 1, static_cast<uint8_t>(type << 1), 1});
    for (std::size_t i = 0; i < payload; ++i)
        out.push_back(static_cast<uint8_t>(0x10 + i));
}

} // namespace

TEST(Corrupt, SliceKeepsStartCodeHeaderAndSize) {
    const Bytes orig = first_p_au();
    ASSERT_GT(orig.size(), 100u);
    Bytes au = orig;
    ASSERT_TRUE(corrupt_au(au, CorruptKind::Slice));
    ASSERT_EQ(au.size(), orig.size());
    const std::size_t hdr = vcl_header_offset(orig);
    ASSERT_GT(hdr, 0u);
    const std::size_t first = hdr + 2;
    for (std::size_t i = 0; i < au.size(); ++i) {
        if (i >= first && i < first + 12)
            EXPECT_EQ(au[i], 0xFF) << i;
        else
            EXPECT_EQ(au[i], orig[i]) << i;
    }
}

TEST(Corrupt, TruncateShrinksToHeaderPlus8) {
    const Bytes orig = first_p_au();
    Bytes au = orig;
    ASSERT_TRUE(corrupt_au(au, CorruptKind::Truncate));
    const std::size_t hdr = vcl_header_offset(orig);
    ASSERT_EQ(au.size(), hdr + 2 + 8);
    EXPECT_TRUE(std::equal(au.begin(), au.end(), orig.begin()));
}

TEST(Corrupt, ReturnsFalseWithoutVcl) {
    Bytes au;
    add_nal(au, 32, 6);
    add_nal(au, 33, 10);
    add_nal(au, 34, 4);
    const Bytes orig = au;
    EXPECT_FALSE(corrupt_au(au, CorruptKind::Slice));
    EXPECT_EQ(au, orig);
    EXPECT_FALSE(corrupt_au(au, CorruptKind::Truncate));
    EXPECT_EQ(au, orig);
}

TEST(Corrupt, ShortVclPayloadClamped) {
    Bytes orig;
    add_nal(orig, 1, 5);
    Bytes au = orig;
    ASSERT_TRUE(corrupt_au(au, CorruptKind::Slice));
    ASSERT_EQ(au.size(), orig.size());
    for (std::size_t i = 0; i < au.size(); ++i)
        EXPECT_EQ(au[i], i < 6 ? orig[i] : 0xFF) << i;
    au = orig;
    ASSERT_TRUE(corrupt_au(au, CorruptKind::Truncate));
    EXPECT_EQ(au, orig); // payload already <= 8
}
