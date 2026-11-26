#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "bitio.hpp"
#include "hevc_headers.hpp"

namespace maya {
namespace {

using Bytes = std::vector<uint8_t>;

HevcSeq make_seq(uint32_t w, uint32_t h) {
    HevcSeq s;
    s.width = w;
    s.height = h;
    const Size c = coded_size(w, h);
    s.coded_width = c.w;
    s.coded_height = c.h;
    return s;
}

Bytes slice(const HevcSliceHdr &h, const HevcSeq &s) {
    std::array<uint8_t, 64> buf{};
    auto r = write_hevc_slice_header(h, s, buf);
    EXPECT_TRUE(r.ok());
    return r.ok() ? Bytes(buf.begin(), buf.begin() + static_cast<long>(r.value())) : Bytes{};
}

// Bit position (1-based count of content bits before the byte_alignment 1 bit), counted from
// the end of the 6-byte start code + NAL header prefix.
std::size_t content_bits(const Bytes &b) {
    std::size_t last = b.size();
    while (last > 6 && b[last - 1] == 0)
        --last;
    const uint8_t v = b[last - 1];
    unsigned tz = 0;
    while (((v >> tz) & 1u) == 0)
        ++tz;
    return (last - 6) * 8 - tz - 1;
}

TEST(HevcHeaders, CodedSizeAndCrop) {
    struct Case {
        uint32_t w, h;
        Size coded;
        CropOffsets crop;
    };
    const Case cases[] = {{2944, 1840, {2944, 1840}, {0, 0}},
                          {2208, 1380, {2240, 1392}, {16, 6}},
                          {1960, 1224, {1984, 1232}, {12, 4}},
                          {1472, 920, {1472, 928}, {0, 4}},
                          {2352, 1472, {2368, 1472}, {8, 0}}};
    for (const Case &c : cases) {
        EXPECT_EQ(coded_size(c.w, c.h), c.coded) << c.w << "x" << c.h;
        EXPECT_EQ(conformance_offsets(make_seq(c.w, c.h)), c.crop) << c.w << "x" << c.h;
    }
}

TEST(HevcHeaders, SliceHeaderGoldenIdr) {
    const Bytes got = slice({true, 0, -2}, make_seq(2944, 1840));
    EXPECT_EQ(got, (Bytes{0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xAF, 0x2E}));
}

TEST(HevcHeaders, SliceHeaderGoldenP) {
    const Bytes got = slice({false, 1, -2}, make_seq(2944, 1840));
    EXPECT_EQ(got, (Bytes{0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0xD0, 0x09, 0x7C, 0x97}));
}

TEST(HevcHeaders, SliceHeaderPocWrap) {
    const Bytes got = slice({false, 300, -2}, make_seq(2944, 1840));
    EXPECT_EQ(got, (Bytes{0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0xD1, 0x61, 0x7C, 0x97}));
}

TEST(HevcHeaders, SliceHeaderSaoOff) {
    HevcSeq on = make_seq(2944, 1840);
    HevcSeq off = on;
    off.sao = false;
    for (const bool idr : {true, false}) {
        const HevcSliceHdr h{idr, 1, -2};
        const Bytes a = slice(h, on);
        const Bytes b = slice(h, off);
        EXPECT_EQ(content_bits(a), content_bits(b) + 2) << "idr=" << idr;
        EXPECT_LE(b.size(), a.size());
    }
}

TEST(HevcHeaders, ParameterSetsStartCodeAndNalType) {
    const HevcSeq s = make_seq(2208, 1380);
    std::array<uint8_t, 256> buf{};
    const unsigned types[] = {32, 33, 34};
    for (unsigned i = 0; i < 3; ++i) {
        Result<std::size_t> r = i == 0   ? write_hevc_vps(s, buf)
                                : i == 1 ? write_hevc_sps(s, buf)
                                         : write_hevc_pps(HevcPic{}, buf);
        ASSERT_TRUE(r.ok());
        ASSERT_GT(r.value(), 6u);
        EXPECT_EQ(buf[0], 0);
        EXPECT_EQ(buf[1], 0);
        EXPECT_EQ(buf[2], 0);
        EXPECT_EQ(buf[3], 1);
        EXPECT_EQ((buf[4] >> 1) & 0x3f, types[i]);
        EXPECT_EQ(buf[5], 0x01);
    }
}

TEST(HevcHeaders, OutputTooSmallIsError) {
    const HevcSeq s = make_seq(2944, 1840);
    std::array<uint8_t, 4> small{};
    EXPECT_FALSE(write_hevc_vps(s, small).ok());
    EXPECT_FALSE(write_hevc_sps(s, small).ok());
    EXPECT_FALSE(write_hevc_pps(HevcPic{}, small).ok());
    EXPECT_FALSE(write_hevc_slice_header({true, 0, 0}, s, small).ok());
    std::array<uint8_t, 8> tiny{};
    EXPECT_FALSE(write_hevc_sps(s, tiny).ok());
}

} // namespace
} // namespace maya
