#include <gtest/gtest.h>

#include <va/va.h>

#include <cstring>

#include "hevc_encoder.hpp"

namespace maya {
namespace {

TEST(HevcEncoderCfg, MakeEncoderConfigCodedSizes) {
    struct C {
        uint32_t w, h, cw, ch;
    };
    const C cases[] = {{2944, 1840, 2944, 1840},
                       {2208, 1380, 2240, 1392},
                       {1960, 1224, 1984, 1232},
                       {1472, 920, 1472, 928},
                       {2352, 1472, 2368, 1472}};
    for (const C &c : cases) {
        const EncoderConfig e = make_encoder_config(c.w, c.h);
        EXPECT_EQ(e.width, c.w);
        EXPECT_EQ(e.height, c.h);
        EXPECT_EQ(e.coded_width, c.cw) << c.w << "x" << c.h;
        EXPECT_EQ(e.coded_height, c.ch) << c.w << "x" << c.h;
        EXPECT_EQ(e.fps, 60u);
        EXPECT_EQ(e.init_qp, 26);
        EXPECT_TRUE(e.full_range);
    }
}

uint32_t features(uint32_t amp, uint32_t sao, uint32_t strong) {
    VAConfigAttribValEncHEVCFeatures f;
    std::memset(&f, 0, sizeof f);
    f.bits.amp = amp & 3u;
    f.bits.sao = sao & 3u;
    f.bits.strong_intra_smoothing = strong & 3u;
    return f.value;
}

TEST(HevcEncoderCfg, MakeHevcSeqFollowsVaFeatures) {
    const EncoderConfig cfg = make_encoder_config(1960, 1224);
    HevcSeq s = make_hevc_seq(
        cfg, features(VA_FEATURE_REQUIRED, VA_FEATURE_REQUIRED, VA_FEATURE_NOT_SUPPORTED), 0);
    EXPECT_TRUE(s.amp);
    EXPECT_TRUE(s.sao);
    EXPECT_FALSE(s.strong_intra);
    EXPECT_EQ(s.width, 1960u);
    EXPECT_EQ(s.height, 1224u);
    EXPECT_EQ(s.coded_width, 1984u);
    EXPECT_EQ(s.coded_height, 1232u);
    EXPECT_TRUE(s.full_range);

    s = make_hevc_seq(
        cfg, features(VA_FEATURE_SUPPORTED, VA_FEATURE_SUPPORTED, VA_FEATURE_SUPPORTED), 0);
    EXPECT_FALSE(s.amp);
    EXPECT_FALSE(s.sao);
    EXPECT_TRUE(s.strong_intra);

    EncoderConfig lim = cfg;
    lim.full_range = false;
    EXPECT_FALSE(make_hevc_seq(lim, 0, 0).full_range);
}

TEST(HevcEncoderCfg, MakeHevcSeqBlockSizes) {
    const EncoderConfig cfg = make_encoder_config(2944, 1840);
    VAConfigAttribValEncHEVCBlockSizes b;
    std::memset(&b, 0, sizeof b);
    b.bits.log2_max_coding_tree_block_size_minus3 = 3u;
    b.bits.log2_max_luma_transform_block_size_minus2 = 3u;
    b.bits.max_max_transform_hierarchy_depth_inter = 3u;
    b.bits.max_max_transform_hierarchy_depth_intra = 3u;
    HevcSeq s = make_hevc_seq(cfg, 0, b.value);
    EXPECT_EQ(s.ctb_log2, 6);
    EXPECT_EQ(s.tb_max_log2, 5);
    // The VA fields are 2 bits wide, so 3 is the largest representable depth.
    EXPECT_EQ(s.depth_inter, 3);
    EXPECT_EQ(s.depth_intra, 3);

    s = make_hevc_seq(cfg, 0, 0);
    EXPECT_EQ(s.ctb_log2, 6);
    EXPECT_EQ(s.tb_max_log2, 5);
    EXPECT_EQ(s.depth_inter, 4); // HevcSeq default when the driver reports nothing
}

} // namespace
} // namespace maya
