#include <gtest/gtest.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <vector>

#include "control_channel.hpp"
#include "maya_proto_codec.hpp"

using namespace maya;

namespace {

struct Msg {
    proto::MsgHeaderView hdr{};
    std::vector<uint8_t> payload;
};

// Client end of the socketpair with a StreamReassembler.
class Client {
  public:
    explicit Client(int fd) : fd_(fd), scratch_(24 + 128 * 1024), re_(scratch_) {}

    template <class T> void send(uint8_t type, const T &v) {
        send_raw(type, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(&v), sizeof v));
    }
    void send_raw(uint8_t type, std::span<const uint8_t> payload) {
        auto h = proto::encode_header(type, static_cast<uint32_t>(payload.size()), 0, 0, 0);
        std::vector<uint8_t> b(h.begin(), h.end());
        b.insert(b.end(), payload.begin(), payload.end());
        ASSERT_EQ(::send(fd_.get(), b.data(), b.size(), MSG_NOSIGNAL),
                  static_cast<ssize_t>(b.size()));
    }

    // Next message within timeout_ms (real). PINGs are skipped unless keep_ping.
    bool read(Msg &out, int timeout_ms = 2000, bool keep_ping = false) {
        for (;;) {
            proto::MessageView m;
            while (re_.next(m)) {
                if (m.hdr.type == MAYA_MSG_PING && !keep_ping)
                    continue;
                out.hdr = m.hdr;
                out.payload.assign(m.payload.begin(), m.payload.end());
                return true;
            }
            if (eof_)
                return false;
            pollfd p{fd_.get(), POLLIN, 0};
            if (::poll(&p, 1, timeout_ms) <= 0)
                return false;
            auto area = re_.write_area();
            ssize_t n = ::recv(fd_.get(), area.data(), area.size(), 0);
            if (n <= 0) {
                eof_ = true;
                continue;
            }
            re_.commit(static_cast<size_t>(n));
        }
    }
    bool eof() const { return eof_; }
    int fd() const { return fd_.get(); }

  private:
    UniqueFd fd_;
    std::vector<uint8_t> scratch_;
    proto::StreamReassembler re_;
    bool eof_ = false;
};

struct Rig {
    std::atomic<uint64_t> fake_now{1'000'000};
    std::mutex mu;
    std::condition_variable cv;
    std::vector<MayaHello> hellos;
    std::vector<uint32_t> idrs, byes;
    std::vector<MayaStats> stats;
    int closed = 0;
    std::unique_ptr<ControlChannel> ch;
    std::unique_ptr<Client> cl;

    explicit Rig(int sndbuf = 0, bool fake_clock = true) {
        int sv[2];
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
        if (sndbuf > 0)
            ::setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
        cl = std::make_unique<Client>(sv[1]);
        ControlHandlers h;
        h.on_hello = [this](const MayaHello &x) { push([&] { hellos.push_back(x); }); };
        h.on_request_idr = [this](uint32_t r) { push([&] { idrs.push_back(r); }); };
        h.on_stats = [this](const MayaStats &s) { push([&] { stats.push_back(s); }); };
        h.on_bye = [this](uint32_t r) { push([&] { byes.push_back(r); }); };
        h.on_closed = [this] { push([&] { ++closed; }); };
        std::function<uint64_t()> clk = [this] { return fake_now.load(); };
        if (!fake_clock)
            clk = now_us;
        ch = std::make_unique<ControlChannel>(std::move(h), clk, 5);
        ch->start(UniqueFd(sv[0]));
    }
    template <class F> void push(F f) {
        {
            std::lock_guard lk(mu);
            f();
        }
        cv.notify_all();
    }
    template <class P> bool wait(P p, int ms = 2000) {
        std::unique_lock lk(mu);
        return cv.wait_for(lk, std::chrono::milliseconds(ms), p);
    }
};

MayaHello make_hello() {
    MayaHello h{};
    h.proto_version = 1;
    h.android_api = 35;
    h.panel_w = 2944;
    h.panel_h = 1840;
    h.panel_ppi_x10 = 2730;
    h.n_refresh = 2;
    h.n_codecs = 1;
    h.refresh_rates_x100[0] = 6000;
    h.refresh_rates_x100[1] = 14400;
    h.codecs[0] = {MAYA_FOURCC_HEVC, 2944, 1840, MAYA_CAP_LOW_LATENCY};
    std::strncpy(h.decoder_name, "c2.mtk.hevc", sizeof h.decoder_name - 1);
    return h;
}

} // namespace

TEST(Control, HelloStoredAndConfigRoundTrip) {
    Rig r;
    MayaHello hello = make_hello();
    r.cl->send(MAYA_MSG_HELLO, hello);
    ASSERT_TRUE(r.wait([&] { return !r.hellos.empty(); }));
    {
        std::lock_guard lk(r.mu);
        EXPECT_EQ(std::memcmp(&r.hellos[0], &hello, sizeof hello), 0);
    }
    MayaConfig cfg{};
    cfg.session_id = 7;
    cfg.codec_fourcc = MAYA_FOURCC_HEVC;
    cfg.enc_w = 2944;
    cfg.enc_h = 1840;
    cfg.link_class = 0;
    ASSERT_TRUE(r.ch->send_config(cfg));
    Msg m;
    ASSERT_TRUE(r.cl->read(m));
    EXPECT_EQ(m.hdr.type, MAYA_MSG_CONFIG);
    MayaConfig got{};
    ASSERT_TRUE(proto::read_payload(m.payload, got));
    EXPECT_EQ(std::memcmp(&got, &cfg, sizeof cfg), 0);
    r.ch->stop();
}

TEST(Control, PingBurstThenPongSetsClock) {
    Rig r;
    constexpr int64_t kOffset = 5'000'000;
    for (int i = 0; i < 8; ++i) {
        Msg m;
        ASSERT_TRUE(r.cl->read(m, 2000, true)) << "ping " << i;
        ASSERT_EQ(m.hdr.type, MAYA_MSG_PING);
        MayaPing ping{};
        ASSERT_TRUE(proto::read_payload(m.payload, ping));
        MayaPong pong{ping.t0_host_us, ping.t0_host_us + kOffset, ping.t0_host_us + kOffset};
        r.cl->send(MAYA_MSG_PONG, pong);
        r.fake_now += PingSchedule::kBurstGapUs;
    }
    r.cl->send(MAYA_MSG_REQUEST_IDR, MayaRequestIdr{1}); // processed after every PONG
    ASSERT_TRUE(r.wait([&] { return !r.idrs.empty(); }));
    r.ch->stop();
    ASSERT_TRUE(r.ch->clock_sync().valid());
    // The fake clock may already have advanced when a PONG is processed, so rtt <= one burst gap
    // and the offset error is at most rtt.
    const int64_t rtt = r.ch->clock_sync().best_rtt_us();
    EXPECT_LE(rtt, static_cast<int64_t>(PingSchedule::kBurstGapUs));
    EXPECT_LE(std::abs(r.ch->clock_sync().offset_us() - kOffset), rtt);
}

TEST(Control, RequestIdrForwarded) {
    Rig r;
    r.cl->send(MAYA_MSG_REQUEST_IDR, MayaRequestIdr{3});
    ASSERT_TRUE(r.wait([&] { return !r.idrs.empty(); }));
    r.ch->stop();
    ASSERT_EQ(r.idrs.size(), 1u);
    EXPECT_EQ(r.idrs[0], 3u);
}

TEST(Control, UnknownTypeSkipped) {
    Rig r;
    std::vector<uint8_t> junk(100, 0xAB);
    r.cl->send_raw(0x55, junk);
    r.cl->send(MAYA_MSG_REQUEST_IDR, MayaRequestIdr{2});
    ASSERT_TRUE(r.wait([&] { return !r.idrs.empty(); }));
    EXPECT_EQ(r.ch->skipped_unknown(), 1u);
    r.ch->stop();
}

TEST(Control, ShortHelloGetsByeInternal) {
    Rig r;
    std::vector<uint8_t> shorty(10, 1);
    r.cl->send_raw(MAYA_MSG_HELLO, shorty);
    Msg m;
    ASSERT_TRUE(r.cl->read(m));
    ASSERT_EQ(m.hdr.type, MAYA_MSG_BYE);
    MayaBye b{};
    ASSERT_TRUE(proto::read_payload(m.payload, b));
    EXPECT_EQ(b.reason, MAYA_BYE_REASON_INTERNAL);
    EXPECT_FALSE(r.cl->read(m)); // EOF
    EXPECT_TRUE(r.cl->eof());
    ASSERT_TRUE(r.wait([&] { return r.closed > 0; }));
    r.ch->stop();
    EXPECT_EQ(r.closed, 1);
    EXPECT_TRUE(r.hellos.empty());
}

TEST(Control, StatsClampedTo32) {
    Rig r;
    MayaStats s{};
    s.frames_recv = 9;
    s.n_samples = 200;
    r.cl->send(MAYA_MSG_STATS, s);
    ASSERT_TRUE(r.wait([&] { return !r.stats.empty(); }));
    r.ch->stop();
    EXPECT_EQ(r.stats[0].n_samples, 32u);
    EXPECT_EQ(r.stats[0].frames_recv, 9u);
}

TEST(Control, ByeForwardedAndClosed) {
    Rig r;
    r.cl->send(MAYA_MSG_BYE, MayaBye{0});
    ASSERT_TRUE(r.wait([&] { return !r.byes.empty(); }));
    EXPECT_EQ(r.byes[0], 0u);
    ::shutdown(r.cl->fd(), SHUT_RDWR);
    ASSERT_TRUE(r.wait([&] { return r.closed > 0; }));
    r.ch->stop();
    EXPECT_EQ(r.closed, 1);
}

TEST(Control, CursorPosLatestWins) {
    Rig r(4096);
    // Stall the socket with a large shape so the position slot cannot drain.
    std::vector<uint32_t> px(128 * 128, 0xFF00FF00u);
    r.ch->send_cursor_shape(MayaCursorShape{1, 128, 128, 0, 0}, px);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    for (int i = 0; i < 500; ++i)
        r.ch->send_cursor_pos(MayaCursorPos{1, i, i, 1, {}});
    MayaConfig cfg{};
    cfg.session_id = 42;
    ASSERT_TRUE(r.ch->send_config(cfg));
    for (int i = 500; i < 1000; ++i)
        r.ch->send_cursor_pos(MayaCursorPos{1, i, i, 1, {}});

    int pos_count = 0, cfg_count = 0, last_x = -1, last_x_prev = -1;
    bool order_ok = true;
    Msg m;
    while (r.cl->read(m, 300)) {
        if (m.hdr.type == MAYA_MSG_CURSOR_POS) {
            MayaCursorPos p{};
            ASSERT_TRUE(proto::read_payload(m.payload, p));
            ++pos_count;
            last_x_prev = last_x;
            last_x = p.x;
            order_ok = order_ok && last_x > last_x_prev;
        } else if (m.hdr.type == MAYA_MSG_CONFIG) {
            ++cfg_count;
        }
    }
    EXPECT_LE(pos_count, 3);
    EXPECT_GE(pos_count, 1);
    EXPECT_EQ(last_x, 999);
    EXPECT_TRUE(order_ok);
    EXPECT_EQ(cfg_count, 1);
    r.ch->stop();
}

TEST(Control, OutboundBoundedNoBlock) {
    Rig r(4096);
    std::vector<uint32_t> px(16 * 1024 / 4, 1);
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i)
        r.ch->send_cursor_shape(MayaCursorShape{static_cast<uint32_t>(i), 64, 64, 0, 0}, px);
    const auto dt = std::chrono::steady_clock::now() - t0;
    EXPECT_LT(dt, std::chrono::seconds(1));
    EXPECT_GT(r.ch->dropped_shapes(), 0u);
    MayaConfig cfg{};
    cfg.session_id = 9;
    ASSERT_TRUE(r.ch->send_config(cfg));
    ASSERT_TRUE(r.ch->send_bye(MAYA_BYE_REASON_NORMAL));

    bool saw_cfg = false, saw_bye = false, order = true;
    Msg m;
    while (r.cl->read(m, 500)) {
        if (m.hdr.type == MAYA_MSG_CONFIG)
            saw_cfg = true;
        if (m.hdr.type == MAYA_MSG_BYE) {
            saw_bye = true;
            order = order && saw_cfg;
        }
    }
    EXPECT_TRUE(saw_cfg);
    EXPECT_TRUE(saw_bye);
    EXPECT_TRUE(order);
    r.ch->stop();
}

TEST(Control, StopJoinsWhenPeerNeverReads) {
    Rig r(4096);
    std::vector<uint32_t> px(128 * 128, 1);
    r.ch->send_cursor_shape(MayaCursorShape{1, 128, 128, 0, 0}, px);
    r.ch->send_bye(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    r.ch->stop(); // must return
    SUCCEED();
}

TEST(Control, NoHelloHandshakeIsSessionConcern) {
    Rig r;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Msg m;
    EXPECT_FALSE(r.cl->read(m, 100)); // nothing but the initial PING
    EXPECT_EQ(r.closed, 0);
    EXPECT_TRUE(r.byes.empty());
    r.ch->stop();
}

// Session teardown does send_bye() immediately followed by stop(): the BYE must still be flushed.
TEST(Control, ByeQueuedRightBeforeStopIsFlushed) {
    for (int i = 0; i < 20; ++i) {
        Rig r;
        ASSERT_TRUE(r.ch->send_bye(MAYA_BYE_REASON_NORMAL));
        r.ch->stop();
        Msg m;
        ASSERT_TRUE(r.cl->read(m)) << "iteration " << i;
        ASSERT_EQ(m.hdr.type, MAYA_MSG_BYE);
        MayaBye b{};
        ASSERT_TRUE(proto::read_payload(m.payload, b));
        EXPECT_EQ(b.reason, MAYA_BYE_REASON_NORMAL);
    }
}

TEST(Control, PongThatAnswersNoPingIsIgnored) {
    Rig r;
    r.cl->send(MAYA_MSG_PONG, MayaPong{123, 456, 457});
    Msg m;
    ASSERT_TRUE(r.cl->read(m, 2000, true));
    ASSERT_EQ(m.hdr.type, MAYA_MSG_PING);
    MayaPing ping{};
    ASSERT_TRUE(proto::read_payload(m.payload, ping));
    r.cl->send(MAYA_MSG_PONG, MayaPong{ping.t0_host_us + 1, 456, 457});
    r.cl->send(MAYA_MSG_REQUEST_IDR, MayaRequestIdr{1}); // processed after the PONGs
    ASSERT_TRUE(r.wait([&] { return !r.idrs.empty(); }));
    r.ch->stop();
    EXPECT_FALSE(r.ch->clock_sync().valid());
}

TEST(Control, QueuedPingsCoalesceWhilePeerDoesNotRead) {
    Rig r(4096);
    std::vector<uint32_t> px(128 * 128, 0xFFFFFFFFu);
    r.ch->send_cursor_shape(MayaCursorShape{1, 128, 128, 0, 0}, px); // blocks the socket
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    for (int i = 0; i < 20; ++i) {
        r.fake_now += PingSchedule::kSteadyGapUs;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    int pings = 0;
    Msg m;
    while (r.cl->read(m, 200, true))
        pings += m.hdr.type == MAYA_MSG_PING;
    EXPECT_GE(pings, 1);
    EXPECT_LE(pings, 2); // one may already be on the wire, at most one waits
    r.ch->stop();
}

TEST(Control, NothingIsDispatchedAfterAnInternalBye) {
    Rig r;
    std::vector<uint8_t> both;
    const auto add = [&](uint8_t type, std::span<const uint8_t> payload) {
        const auto hdr = proto::encode_header(type, static_cast<uint32_t>(payload.size()), 0, 0, 0);
        both.insert(both.end(), hdr.begin(), hdr.end());
        both.insert(both.end(), payload.begin(), payload.end());
    };
    const uint8_t short_hello[4] = {1, 0, 0, 0};
    const MayaRequestIdr idr{1};
    add(MAYA_MSG_HELLO, short_hello);
    add(MAYA_MSG_REQUEST_IDR, {reinterpret_cast<const uint8_t *>(&idr), sizeof idr});
    ASSERT_EQ(::send(r.cl->fd(), both.data(), both.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(both.size())); // one segment: both arrive in one read
    ASSERT_TRUE(r.wait([&] { return r.closed == 1; }));
    std::lock_guard lk(r.mu);
    EXPECT_TRUE(r.idrs.empty());
}
