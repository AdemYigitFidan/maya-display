#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#include "control_client.hpp"

using namespace maya::client;
namespace proto = maya::proto;

namespace {

uint64_t g_now = 0;
uint64_t fake_clock() { return g_now; }
uint64_t stepping_clock() { return g_now += 5; }

struct Sent {
    uint8_t type;
    std::vector<uint8_t> payload;
};

struct FakeTx : ControlTx {
    std::vector<Sent> sent;
    bool send(uint8_t type, std::span<const uint8_t> p) override {
        sent.push_back({type, std::vector<uint8_t>(p.begin(), p.end())});
        return true;
    }
    int count(uint8_t type) const {
        int n = 0;
        for (auto &s : sent)
            n += s.type == type;
        return n;
    }
};

struct FakeCfg : ConfigListener {
    int calls = 0;
    MayaConfig last{};
    void on_config(const MayaConfig &c) override { ++calls; last = c; }
};

struct FakeCursor : CursorSink {
    int shapes = 0, poses = 0;
    size_t argb_size = 0;
    MayaCursorPos last_pos{};
    void on_cursor_shape(const MayaCursorShape &, std::span<const uint8_t> argb) override {
        ++shapes;
        argb_size = argb.size();
    }
    void on_cursor_pos(const MayaCursorPos &p) override { ++poses; last_pos = p; }
};

std::string golden() {
    std::ifstream f(std::string(MAYA_GOLDEN_DIR) + "/hello_caps_golden.json");
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

proto::MessageView view(uint8_t type, const std::vector<uint8_t> &p) {
    proto::MessageView v{};
    v.hdr.type = type;
    v.hdr.len = static_cast<uint32_t>(p.size());
    v.payload = p;
    return v;
}

template <class T> std::vector<uint8_t> bytes(const T &v) {
    std::vector<uint8_t> b(sizeof(T));
    std::memcpy(b.data(), &v, sizeof(T));
    return b;
}

struct Fixture : ::testing::Test {
    FakeTx tx;
    Stats stats;
    FakeCfg cfg;
    FakeCursor cur;
    void SetUp() override { g_now = 0; }
};

} // namespace

TEST_F(Fixture, SendsHelloOnConnect) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    cc.on_connected();
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_HELLO);
    MayaHello h;
    ASSERT_TRUE(proto::read_payload(tx.sent[0].payload, h));
    EXPECT_EQ(tx.sent[0].payload.size(), sizeof(MayaHello));
    EXPECT_EQ(h.proto_version, 1);
    EXPECT_EQ(h.panel_w, 2944);
    EXPECT_EQ(h.panel_h, 1840);
    EXPECT_EQ(h.n_refresh, 4);
    EXPECT_EQ(h.n_codecs, 3);
    EXPECT_EQ(h.codecs[0].fourcc, MAYA_FOURCC_HEVC);
    EXPECT_STREQ(h.decoder_name, "c2.mtk.hevc.decoder.lowlatency");
}

TEST_F(Fixture, BadCapsJsonSendsByeInternal) {
    ControlClient cc(tx, stats, cfg, cur, "{", fake_clock);
    cc.on_connected();
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_BYE);
}

TEST_F(Fixture, PingGetsPong) {
    ControlClient cc(tx, stats, cfg, cur, golden(), stepping_clock);
    cc.on_connected();
    tx.sent.clear();
    auto p = bytes(MayaPing{123456789ull});
    cc.on_control_message(view(MAYA_MSG_PING, p));
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_PONG);
    MayaPong pong;
    ASSERT_TRUE(proto::read_payload(tx.sent[0].payload, pong));
    EXPECT_EQ(pong.t0_host_us, 123456789ull);
    EXPECT_LE(pong.t1_client_rx_us, pong.t2_client_tx_us);
    EXPECT_GT(pong.t1_client_rx_us, 0u);
}

TEST_F(Fixture, ShortConfigSendsByeInternal) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    std::vector<uint8_t> shortp(sizeof(MayaConfig) - 1);
    cc.on_control_message(view(MAYA_MSG_CONFIG, shortp));
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_BYE);
    MayaBye b;
    ASSERT_TRUE(proto::read_payload(tx.sent[0].payload, b));
    EXPECT_EQ(b.reason, MAYA_BYE_REASON_INTERNAL);
    EXPECT_EQ(cfg.calls, 0);
}

TEST_F(Fixture, ConfigForwardedToListener) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    MayaConfig c{};
    c.session_id = 7;
    c.enc_w = 2944;
    c.enc_h = 1840;
    cc.on_control_message(view(MAYA_MSG_CONFIG, bytes(c)));
    EXPECT_EQ(cfg.calls, 1);
    EXPECT_EQ(cfg.last.session_id, 7u);
    EXPECT_EQ(cfg.last.enc_w, 2944);
    EXPECT_TRUE(tx.sent.empty());
}

TEST_F(Fixture, StatsEvery1s) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    g_now = 0;
    cc.on_connected();
    tx.sent.clear();
    stats.recv = 5;
    cc.on_tick(999000);
    EXPECT_EQ(tx.count(MAYA_MSG_STATS), 0);
    cc.on_tick(1000000);
    ASSERT_EQ(tx.count(MAYA_MSG_STATS), 1);
    MayaStats st;
    ASSERT_TRUE(proto::read_payload(tx.sent[0].payload, st));
    EXPECT_EQ(tx.sent[0].payload.size(), sizeof(MayaStats));
    EXPECT_EQ(st.frames_recv, 5u);
    EXPECT_EQ(st.interval_ms, 1000u);
    cc.on_tick(1999000);
    EXPECT_EQ(tx.count(MAYA_MSG_STATS), 1);
    cc.on_tick(2000000);
    EXPECT_EQ(tx.count(MAYA_MSG_STATS), 2);
}

TEST_F(Fixture, TickAndDisconnectWithoutConnectAreTolerated) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    cc.on_disconnected();
    cc.on_tick(5000000);
    cc.on_tick(5500000);
    EXPECT_EQ(tx.count(MAYA_MSG_STATS), 0);
    cc.on_tick(6000000);
    EXPECT_EQ(tx.count(MAYA_MSG_STATS), 1);
}

TEST_F(Fixture, CursorShapeAndPosForwarded) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    MayaCursorShape s{};
    s.shape_id = 1;
    s.w = 2;
    s.h = 2;
    auto p = bytes(s);
    p.resize(p.size() + 16);
    cc.on_control_message(view(MAYA_MSG_CURSOR_SHAPE, p));
    EXPECT_EQ(cur.shapes, 1);
    EXPECT_EQ(cur.argb_size, 16u);
    MayaCursorPos pos{};
    pos.x = 10;
    pos.visible = 1;
    cc.on_control_message(view(MAYA_MSG_CURSOR_POS, bytes(pos)));
    EXPECT_EQ(cur.poses, 1);
    EXPECT_EQ(cur.last_pos.x, 10);
}

TEST_F(Fixture, MalformedCursorShapeIgnored) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    MayaCursorShape s{};
    s.w = 2;
    s.h = 2;
    auto p = bytes(s);
    p.resize(p.size() + 15);
    cc.on_control_message(view(MAYA_MSG_CURSOR_SHAPE, p));
    EXPECT_EQ(cur.shapes, 0);
    EXPECT_TRUE(tx.sent.empty());
}

TEST_F(Fixture, RequestIdrSendsReason) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    cc.request_idr(MAYA_IDR_REASON_CONFIG_CHANGE);
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_REQUEST_IDR);
    MayaRequestIdr r;
    ASSERT_TRUE(proto::read_payload(tx.sent[0].payload, r));
    EXPECT_EQ(r.reason, 3u);
}

TEST_F(Fixture, SendByeCarriesReason) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    cc.send_bye(MAYA_BYE_REASON_NORMAL);
    ASSERT_EQ(tx.sent.size(), 1u);
    EXPECT_EQ(tx.sent[0].type, MAYA_MSG_BYE);
}

TEST_F(Fixture, HostByeIsLoggedOnly) {
    ControlClient cc(tx, stats, cfg, cur, golden(), fake_clock);
    cc.on_control_message(view(MAYA_MSG_BYE, bytes(MayaBye{MAYA_BYE_REASON_VERSION})));
    EXPECT_TRUE(tx.sent.empty());
}
