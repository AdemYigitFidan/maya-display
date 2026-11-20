#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

#include "annexb.hpp"

using maya::tools::AccessUnit;
using maya::tools::Nal;

namespace {

using Bytes = std::vector<uint8_t>;

// Appends a NAL with a 3- or 4-byte start code. `first_slice` only matters for VCL types.
void add_nal(Bytes &out, uint8_t type, bool four_byte_sc, bool first_slice = true,
             std::size_t body = 5) {
    if (four_byte_sc)
        out.push_back(0);
    out.insert(out.end(), {0, 0, 1});
    out.push_back(static_cast<uint8_t>(type << 1));
    out.push_back(1); // layer 0, tid+1 = 1
    if (type < 32)
        out.push_back(first_slice ? 0x80 : 0x00);
    for (std::size_t i = 0; i < body; ++i)
        out.push_back(static_cast<uint8_t>(0x10 + i)); // never 00 00
}

void expect_coverage(const std::vector<AccessUnit> &aus, std::size_t total) {
    std::size_t pos = 0;
    for (const auto &au : aus) {
        EXPECT_EQ(au.offset, pos);
        EXPECT_GT(au.size, 0u);
        pos += au.size;
    }
    EXPECT_EQ(pos, total);
}

} // namespace

TEST(AnnexB, EmptyInput) {
    EXPECT_TRUE(maya::tools::split_nals_hevc({}).empty());
    EXPECT_TRUE(maya::tools::split_aus_hevc({}).empty());
}

TEST(AnnexB, SplitNalsStartCodeLengths) {
    Bytes b;
    add_nal(b, 32, true);
    std::size_t second = b.size();
    add_nal(b, 33, false);
    auto nals = maya::tools::split_nals_hevc(b);
    ASSERT_EQ(nals.size(), 2u);
    EXPECT_EQ(nals[0].offset, 0u);
    EXPECT_EQ(nals[0].type, 32);
    EXPECT_EQ(nals[0].size, second);
    EXPECT_EQ(nals[1].offset, second);
    EXPECT_EQ(nals[1].type, 33);
    EXPECT_EQ(nals[1].size, b.size() - second);
}

TEST(AnnexB, ParamSetsIdrAndTwoTrail) {
    Bytes b;
    add_nal(b, 32, true);
    add_nal(b, 33, true);
    add_nal(b, 34, false);
    add_nal(b, 19, true); // IDR_W_RADL
    add_nal(b, 1, false); // TRAIL_R
    add_nal(b, 1, true);  // TRAIL_R
    auto aus = maya::tools::split_aus_hevc(b);
    ASSERT_EQ(aus.size(), 3u);
    EXPECT_TRUE(aus[0].irap);
    EXPECT_TRUE(aus[0].has_param_sets);
    EXPECT_FALSE(aus[1].irap);
    EXPECT_FALSE(aus[1].has_param_sets);
    EXPECT_FALSE(aus[2].irap);
    EXPECT_FALSE(aus[2].has_param_sets);
    expect_coverage(aus, b.size());
}

TEST(AnnexB, MultiSliceStaysInOneAu) {
    Bytes b;
    add_nal(b, 19, true, true);
    add_nal(b, 19, false, false); // second slice of the same picture
    add_nal(b, 1, true, true);
    add_nal(b, 1, true, false);
    auto aus = maya::tools::split_aus_hevc(b);
    ASSERT_EQ(aus.size(), 2u);
    EXPECT_TRUE(aus[0].irap);
    EXPECT_FALSE(aus[1].irap);
    expect_coverage(aus, b.size());
}

TEST(AnnexB, SuffixSeiStaysAndAudStartsNewAu) {
    Bytes b;
    add_nal(b, 35, true); // AUD
    add_nal(b, 19, true);
    add_nal(b, 40, true); // suffix SEI: current AU
    add_nal(b, 36, true); // end of sequence: current AU
    add_nal(b, 35, true); // AUD: new AU
    add_nal(b, 1, true);
    add_nal(b, 40, false);
    auto aus = maya::tools::split_aus_hevc(b);
    ASSERT_EQ(aus.size(), 2u);
    EXPECT_TRUE(aus[0].irap);
    EXPECT_FALSE(aus[1].irap);
    expect_coverage(aus, b.size());
}

TEST(AnnexB, PrefixSeiAndParamSetsBelongToNextPicture) {
    Bytes b;
    add_nal(b, 1, true);
    add_nal(b, 39, true); // prefix SEI starts the next AU
    add_nal(b, 32, true);
    add_nal(b, 33, true);
    add_nal(b, 34, true);
    add_nal(b, 21, true); // CRA
    auto aus = maya::tools::split_aus_hevc(b);
    ASSERT_EQ(aus.size(), 2u);
    EXPECT_FALSE(aus[0].has_param_sets);
    EXPECT_TRUE(aus[1].irap);
    EXPECT_TRUE(aus[1].has_param_sets);
    expect_coverage(aus, b.size());
}

TEST(AnnexB, IrapRange) {
    for (uint8_t t = 0; t < 32; ++t) {
        Bytes b;
        add_nal(b, t, true);
        auto aus = maya::tools::split_aus_hevc(b);
        ASSERT_EQ(aus.size(), 1u);
        EXPECT_EQ(aus[0].irap, t >= 16 && t <= 23) << int(t);
    }
}

TEST(AnnexB, RealClip) {
    std::ifstream f(std::string(MAYA_TEST_DATA_DIR) + "/short_1472x920.hevc", std::ios::binary);
    ASSERT_TRUE(f.good());
    Bytes data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    ASSERT_EQ(data.size(), 773210u);
    auto aus = maya::tools::split_aus_hevc(data);
    ASSERT_EQ(aus.size(), 180u);
    EXPECT_TRUE(aus[0].irap);
    EXPECT_TRUE(aus[0].has_param_sets);
    expect_coverage(aus, data.size());
}
