#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "core/hello_caps.hpp"
#include "maya_proto_codec.hpp"

using namespace maya::client;

namespace {

std::string read_golden() {
    std::ifstream f(std::string(MAYA_GOLDEN_DIR) + "/hello_caps_golden.json");
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

} // namespace

TEST(HelloCaps, ParsesGolden) {
    std::string json = read_golden();
    ASSERT_FALSE(json.empty());
    HelloCaps c;
    ASSERT_TRUE(parse_hello_caps(json, c));
    EXPECT_EQ(c.android_api, 36);
    EXPECT_EQ(c.panel_w, 2944);
    EXPECT_EQ(c.panel_h, 1840);
    EXPECT_EQ(c.panel_ppi_x10, 2730);
    ASSERT_EQ(c.n_refresh, 4);
    EXPECT_EQ(c.refresh_x100[0], 14400);
    EXPECT_EQ(c.refresh_x100[1], 12000);
    EXPECT_EQ(c.refresh_x100[2], 6000);
    EXPECT_EQ(c.refresh_x100[3], 3000);
    ASSERT_EQ(c.n_codecs, 3);
    EXPECT_EQ(c.codecs[0].fourcc, MAYA_FOURCC_HEVC);
    EXPECT_EQ(c.codecs[0].max_w, 4096);
    EXPECT_EQ(c.codecs[0].max_h, 2176);
    EXPECT_EQ(c.codecs[0].flags, 3u);
    EXPECT_EQ(c.codecs[1].fourcc, MAYA_FOURCC_AV1);
    EXPECT_EQ(c.codecs[1].flags, 3u);
    EXPECT_EQ(c.codecs[2].fourcc, MAYA_FOURCC_AVC);
    EXPECT_EQ(c.codecs[2].max_w, 4096);
    EXPECT_EQ(c.decoder, "c2.mtk.hevc.decoder.lowlatency");
    EXPECT_EQ(c.decoder_fallback, "c2.mtk.hevc.decoder");
}

TEST(HelloCaps, AcceptsCompactAndPaddedWhitespace) {
    HelloCaps c;
    ASSERT_TRUE(parse_hello_caps(
        "\n {\t\"android_api\" : 34 ,\"panel_w\":1,\"panel_h\":2,\"panel_ppi_x10\":3,"
        "\"extra\":{\"a\":[1,2,{\"b\":null}],\"c\":true},\"refresh_x100\" : [ 6000 ],"
        "\"codecs\":[],\"decoder\":\"x\"}\n",
        c));
    EXPECT_EQ(c.android_api, 34);
    EXPECT_EQ(c.n_refresh, 1);
    EXPECT_EQ(c.n_codecs, 0);
    EXPECT_TRUE(c.decoder_fallback.empty());
}

TEST(HelloCaps, RejectsMalformed) {
    std::string json = read_golden();
    HelloCaps c;
    EXPECT_FALSE(parse_hello_caps(json.substr(0, json.size() / 2), c)); // truncated
    EXPECT_FALSE(parse_hello_caps("", c));
    EXPECT_FALSE(parse_hello_caps("{}", c));
    std::string no_w = json;
    auto pos = no_w.find("\"panel_w\"");
    ASSERT_NE(pos, std::string::npos);
    no_w.replace(pos, 9, "\"panel_x\"");
    EXPECT_FALSE(parse_hello_caps(no_w, c));
}

TEST(BuildHello, ClampsAndTerminates) {
    HelloCaps c;
    c.android_api = 36;
    c.panel_w = 2944;
    c.panel_h = 1840;
    c.panel_ppi_x10 = 2730;
    c.n_refresh = 12;
    c.n_codecs = 10;
    for (size_t i = 0; i < 8; ++i) {
        c.refresh_x100[i] = static_cast<uint16_t>(1000 + i);
        c.codecs[i].fourcc = MAYA_FOURCC_HEVC;
    }
    c.decoder = std::string(100, 'a');
    MayaHello h = build_hello(c);
    EXPECT_EQ(sizeof(h), 188u);
    EXPECT_EQ(h.proto_version, 1);
    EXPECT_EQ(h.n_refresh, 8);
    EXPECT_EQ(h.n_codecs, 8);
    EXPECT_EQ(h.refresh_rates_x100[7], 1007);
    EXPECT_EQ(h.decoder_name[63], 0);
    EXPECT_EQ(std::strlen(h.decoder_name), 63u);

    HelloCaps d;
    d.n_refresh = 1;
    d.refresh_x100[0] = 6000;
    MayaHello h2 = build_hello(d);
    EXPECT_EQ(h2.refresh_rates_x100[1], 0);
    EXPECT_EQ(h2.codecs[0].fourcc, 0u);
    EXPECT_EQ(h2.decoder_name[0], 0);
}

TEST(MakePong, CopiesT0) {
    MayaPing p{0x1122334455667788ull};
    MayaPong r = make_pong(p, 10, 20);
    EXPECT_EQ(r.t0_host_us, 0x1122334455667788ull);
    EXPECT_EQ(r.t1_client_rx_us, 10u);
    EXPECT_EQ(r.t2_client_tx_us, 20u);
}

namespace {
std::vector<uint8_t> shape_payload(uint16_t w, uint16_t h, size_t extra_bytes) {
    MayaCursorShape s{};
    s.shape_id = 1;
    s.w = w;
    s.h = h;
    std::vector<uint8_t> v(sizeof s + extra_bytes);
    std::memcpy(v.data(), &s, sizeof s);
    return v;
}
} // namespace

TEST(ValidateCursorShape, Valid) { EXPECT_TRUE(validate_cursor_shape(shape_payload(2, 2, 16))); }
TEST(ValidateCursorShape, LengthMismatch) {
    EXPECT_FALSE(validate_cursor_shape(shape_payload(2, 2, 15)));
    EXPECT_FALSE(validate_cursor_shape(shape_payload(2, 2, 17)));
}
TEST(ValidateCursorShape, ZeroWidth) { EXPECT_FALSE(validate_cursor_shape(shape_payload(0, 2, 0))); }
TEST(ValidateCursorShape, TooWide) {
    EXPECT_FALSE(validate_cursor_shape(shape_payload(257, 1, 257 * 4)));
}
TEST(ValidateCursorShape, MaxSizeOk) {
    EXPECT_TRUE(validate_cursor_shape(shape_payload(256, 256, 256 * 256 * 4)));
}
TEST(ValidateCursorShape, ShortPayload) {
    std::vector<uint8_t> v(11);
    EXPECT_FALSE(validate_cursor_shape(v));
}
