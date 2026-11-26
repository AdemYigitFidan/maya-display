#include <gtest/gtest.h>

#include <array>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hevc_headers.hpp"
#include "hevc_sps_parse.hpp"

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

Bytes sps_bytes(const HevcSeq &s) {
    std::array<uint8_t, 256> buf{};
    auto r = write_hevc_sps(s, buf);
    EXPECT_TRUE(r.ok());
    return r.ok() ? Bytes(buf.begin(), buf.begin() + static_cast<long>(r.value())) : Bytes{};
}

TEST(HevcSps, RoundTripAllModes) {
    const uint32_t modes[][2] = {
        {2944, 1840}, {2208, 1380}, {1960, 1224}, {1472, 920}, {2352, 1472}};
    for (const auto &m : modes) {
        const HevcSeq s = make_seq(m[0], m[1]);
        const Bytes b = sps_bytes(s);
        auto r = parse_hevc_sps(b);
        ASSERT_TRUE(r.ok()) << m[0] << "x" << m[1];
        const HevcSps &p = r.value();
        const CropOffsets crop = conformance_offsets(s);
        EXPECT_EQ(p.nal_unit_type, 33);
        EXPECT_EQ(p.pic_width, s.coded_width);
        EXPECT_EQ(p.pic_height, s.coded_height);
        EXPECT_EQ(p.conf_right, crop.right);
        EXPECT_EQ(p.conf_bottom, crop.bottom);
        EXPECT_EQ(p.conf_left, 0u);
        EXPECT_EQ(p.conf_top, 0u);
        EXPECT_EQ(p.conformance_window_flag, crop.right != 0 || crop.bottom != 0);
        EXPECT_EQ(p.max_dec_pic_buffering_minus1, 1);
        EXPECT_EQ(p.max_num_reorder_pics, 0);
        EXPECT_EQ(p.max_latency_increase_plus1, 0);
        EXPECT_EQ(p.profile_idc, 1);
        EXPECT_EQ(p.level_idc, 153);
        EXPECT_EQ(p.chroma_format_idc, 1);
        EXPECT_TRUE(p.video_full_range_flag);
        EXPECT_TRUE(p.video_signal_type_present);
        EXPECT_TRUE(p.colour_description_present);
        EXPECT_EQ(p.colour_primaries, 1);
        EXPECT_EQ(p.transfer_characteristics, 1);
        EXPECT_EQ(p.matrix_coefficients, 1);
        EXPECT_EQ(p.video_format, 5);
        EXPECT_EQ(p.log2_max_poc_lsb, 8);
        EXPECT_FALSE(p.temporal_mvp);
        EXPECT_TRUE(p.amp);
        EXPECT_TRUE(p.sao);
        EXPECT_FALSE(p.strong_intra);
        EXPECT_FALSE(p.pcm);
        EXPECT_TRUE(p.vui_present);
        EXPECT_EQ(p.bit_depth_luma, 8u);
        EXPECT_EQ(p.bit_depth_chroma, 8u);
    }
}

TEST(HevcSps, ChangedFieldIsReparsed) {
    HevcSeq s = make_seq(2944, 1840);
    s.full_range = false;
    s.max_dec_pic_buffering_minus1 = 2;
    s.colour_primaries = 9;
    auto r = parse_hevc_sps(sps_bytes(s));
    ASSERT_TRUE(r.ok());
    EXPECT_FALSE(r.value().video_full_range_flag);
    EXPECT_EQ(r.value().max_dec_pic_buffering_minus1, 2);
    EXPECT_EQ(r.value().colour_primaries, 9);
}

bool has_epb_pattern(const Bytes &b) {
    for (std::size_t i = 6; i + 2 < b.size(); ++i)
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 3)
            return true;
    return false;
}

TEST(HevcSps, EpbCaseSurvives) {
    bool found = false;
    for (uint32_t w = 16; w <= 4096 && !found; w += 16) {
        for (uint32_t h = 16; h <= 4096; h += 16) {
            const HevcSeq s = make_seq(w, h);
            const Bytes b = sps_bytes(s);
            if (!has_epb_pattern(b))
                continue;
            found = true;
            auto r = parse_hevc_sps(b);
            ASSERT_TRUE(r.ok()) << w << "x" << h;
            EXPECT_EQ(r.value().pic_width, s.coded_width);
            EXPECT_EQ(r.value().pic_height, s.coded_height);
            EXPECT_EQ(r.value().level_idc, 153);
            EXPECT_EQ(r.value().colour_primaries, 1);
            EXPECT_EQ(r.value().conf_right, conformance_offsets(s).right);
            break;
        }
    }
    EXPECT_TRUE(found) << "no size in 16..4096 produced an emulation-prevention byte in the SPS";
}

TEST(HevcSps, FfmpegNativeSps) {
    std::ifstream f(std::string(MAYA_TEST_DATA_DIR) + "/sps_ffmpeg_native.bin", std::ios::binary);
    ASSERT_TRUE(f.good());
    const Bytes b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto r = parse_hevc_sps(b);
    ASSERT_TRUE(r.ok());
    const HevcSps &p = r.value();
    EXPECT_EQ(p.pic_width, 2944u);
    EXPECT_EQ(p.pic_height, 1840u);
    EXPECT_FALSE(p.conformance_window_flag);
    EXPECT_EQ(p.level_idc, 150);
    EXPECT_EQ(p.log2_max_poc_lsb, 12);
    EXPECT_EQ(p.max_dec_pic_buffering_minus1, 1);
    EXPECT_EQ(p.max_num_reorder_pics, 0);
    EXPECT_EQ(p.max_latency_increase_plus1, 0);
    EXPECT_TRUE(p.amp);
    EXPECT_TRUE(p.sao);
    EXPECT_FALSE(p.strong_intra);
    EXPECT_EQ(p.video_format, 5);
    EXPECT_FALSE(p.video_full_range_flag);
    EXPECT_EQ(p.colour_primaries, 1);
    EXPECT_EQ(p.transfer_characteristics, 1);
    EXPECT_EQ(p.matrix_coefficients, 1);
}

TEST(HevcSps, MalformedInputs) {
    EXPECT_FALSE(parse_hevc_sps({}).ok());
    const Bytes only_start{0, 0, 0, 1};
    EXPECT_FALSE(parse_hevc_sps(only_start).ok());
    std::array<uint8_t, 64> buf{};
    auto n = write_hevc_vps(make_seq(2944, 1840), buf);
    ASSERT_TRUE(n.ok());
    EXPECT_FALSE(parse_hevc_sps(std::span<const uint8_t>(buf.data(), n.value())).ok());

    const Bytes full = sps_bytes(make_seq(2944, 1840));
    ASSERT_GT(full.size(), 20u);
    EXPECT_FALSE(parse_hevc_sps(std::span<const uint8_t>(full.data(), 20)).ok());

    // sps_max_sub_layers_minus1 = 6 with the stream ending inside profile_tier_level.
    Bytes sub = {0, 0, 0, 1, 0x42, 0x01, 0x0D, 0x01};
    EXPECT_FALSE(parse_hevc_sps(sub).ok());

    // seq_parameter_set_id with a runaway ue(v) prefix (all zero bits).
    Bytes zeros = full;
    for (std::size_t i = 6 + 15; i < zeros.size(); ++i)
        zeros[i] = 0;
    EXPECT_FALSE(parse_hevc_sps(zeros).ok());
}

} // namespace
} // namespace maya
