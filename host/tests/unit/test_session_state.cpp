#include <gtest/gtest.h>

#include <cstring>

#include "maya_proto.h"
#include "session_state.hpp"

using namespace maya;

namespace {
SessionFsm fsm_at(SState target) {
    SessionFsm f(false);
    switch (target) {
    case SState::WaitDevice:
        break;
    case SState::Reverse:
        f.on(SEvent::DeviceReady);
        break;
    case SState::WaitClient:
        f.on(SEvent::DeviceReady);
        f.on(SEvent::ReverseOk);
        break;
    case SState::Handshake:
        f = fsm_at(SState::WaitClient);
        f.on(SEvent::ClientsConnected);
        break;
    case SState::Streaming:
        f = fsm_at(SState::Handshake);
        f.on(SEvent::HelloOk);
        break;
    case SState::Teardown:
        f = fsm_at(SState::Streaming);
        f.on(SEvent::ClientGone);
        break;
    case SState::Stopped:
        f = fsm_at(SState::Teardown);
        f.on(SEvent::StopRequested);
        f.on(SEvent::TeardownDone);
        break;
    }
    return f;
}
} // namespace

TEST(SessionFsm, Table) {
    struct Row {
        SState from;
        SEvent ev;
        SState to;
    };
    const Row rows[] = {
        {SState::WaitDevice, SEvent::DeviceReady, SState::Reverse},
        {SState::Reverse, SEvent::ReverseOk, SState::WaitClient},
        {SState::Reverse, SEvent::ReverseFailed, SState::WaitDevice},
        {SState::WaitClient, SEvent::ClientsConnected, SState::Handshake},
        {SState::Handshake, SEvent::HelloOk, SState::Streaming},
        {SState::Handshake, SEvent::HelloRejected, SState::Teardown},
        {SState::Handshake, SEvent::HandshakeTimeout, SState::Teardown},
        {SState::Streaming, SEvent::ClientGone, SState::Teardown},
        {SState::Streaming, SEvent::ByeReceived, SState::Teardown},
        {SState::Streaming, SEvent::ModeChanged, SState::Streaming},
        {SState::Teardown, SEvent::TeardownDone, SState::WaitDevice},
    };
    for (const Row &r : rows) {
        SessionFsm f = fsm_at(r.from);
        ASSERT_EQ(f.state(), r.from);
        f.on(r.ev);
        EXPECT_EQ(f.state(), r.to)
            << "from " << static_cast<int>(r.from) << " ev " << static_cast<int>(r.ev);
        EXPECT_FALSE(f.stopping());
    }
}

TEST(SessionFsm, NoAdbMode) {
    SessionFsm f(true);
    EXPECT_EQ(f.state(), SState::WaitClient);
    f.on(SEvent::ClientsConnected);
    EXPECT_EQ(f.state(), SState::Handshake);
    f.on(SEvent::HelloOk);
    f.on(SEvent::ByeReceived);
    EXPECT_EQ(f.state(), SState::Teardown);
    f.on(SEvent::TeardownDone);
    EXPECT_EQ(f.state(), SState::WaitClient);
}

TEST(SessionFsm, InvalidPairsLeaveStateUnchanged) {
    const SState states[] = {SState::WaitDevice, SState::Reverse,   SState::WaitClient,
                             SState::Handshake,  SState::Streaming, SState::Teardown};
    struct Valid {
        SState s;
        SEvent e;
    };
    const Valid valid[] = {
        {SState::WaitDevice, SEvent::DeviceReady},
        {SState::Reverse, SEvent::ReverseOk},
        {SState::Reverse, SEvent::ReverseFailed},
        {SState::WaitClient, SEvent::ClientsConnected},
        {SState::Handshake, SEvent::HelloOk},
        {SState::Handshake, SEvent::HelloRejected},
        {SState::Handshake, SEvent::HandshakeTimeout},
        {SState::Streaming, SEvent::ClientGone},
        {SState::Streaming, SEvent::ByeReceived},
        {SState::Streaming, SEvent::ModeChanged},
        {SState::Teardown, SEvent::TeardownDone},
    };
    int checked = 0;
    for (SState s : states) {
        for (int ei = 0; ei <= static_cast<int>(SEvent::TeardownDone); ++ei) {
            auto e = static_cast<SEvent>(ei);
            bool is_valid = false;
            for (const Valid &v : valid)
                is_valid = is_valid || (v.s == s && v.e == e);
            if (is_valid)
                continue;
            SessionFsm f = fsm_at(s);
            f.on(e);
            EXPECT_EQ(f.state(), s) << "state " << static_cast<int>(s) << " ev " << ei;
            ++checked;
        }
    }
    EXPECT_GT(checked, 40);
}

TEST(SessionFsm, StopRequestedFromAnyState) {
    const SState states[] = {SState::WaitDevice, SState::Reverse,   SState::WaitClient,
                             SState::Handshake,  SState::Streaming, SState::Teardown};
    for (SState s : states) {
        SessionFsm f = fsm_at(s);
        f.on(SEvent::StopRequested);
        EXPECT_EQ(f.state(), SState::Teardown);
        EXPECT_TRUE(f.stopping());
        f.on(SEvent::TeardownDone);
        EXPECT_EQ(f.state(), SState::Stopped);
        // Stopped is terminal.
        f.on(SEvent::DeviceReady);
        f.on(SEvent::StopRequested);
        EXPECT_EQ(f.state(), SState::Stopped);
    }
}

TEST(IdrRetryGate, Table) {
    IdrRetryGate g;
    EXPECT_TRUE(g.allow(1'000'000));
    EXPECT_FALSE(g.allow(1'050'000));
    EXPECT_TRUE(g.allow(1'100'001));
    g.on_success();
    EXPECT_TRUE(g.allow(1'100'002));
}

TEST(IdrRetryGate, ExactBoundaryAndOneRequestPer100msOverALongRun) {
    IdrRetryGate g;
    EXPECT_TRUE(g.allow(1'000'000));
    EXPECT_FALSE(g.allow(1'099'999));
    EXPECT_TRUE(g.allow(1'100'000)); // exactly 100 ms
    IdrRetryGate h;
    int allowed = 0;
    for (uint64_t t = 0; t <= 350'000; t += 10'000)
        allowed += h.allow(2'000'000 + t) ? 1 : 0;
    EXPECT_EQ(allowed, 4); // at 0, 100, 200 and 300 ms
}

TEST(SessionFsm, NoAdbStopEndsInStopped) {
    SessionFsm f(true);
    f.on(SEvent::StopRequested);
    EXPECT_EQ(f.state(), SState::Teardown);
    f.on(SEvent::TeardownDone);
    EXPECT_EQ(f.state(), SState::Stopped);
}

TEST(IdrRetryGate, TenFailuresAtMost2Per100ms) {
    IdrRetryGate g;
    int allowed = 0;
    for (int i = 0; i < 10; ++i)
        allowed += g.allow(5'000'000u + static_cast<uint64_t>(i) * 10'000u) ? 1 : 0;
    EXPECT_LE(allowed, 2);
    EXPECT_GE(allowed, 1);
}

namespace {
MayaHello hello(uint16_t ver, uint8_t n, uint16_t w, uint16_t h,
                uint32_t fourcc = MAYA_FOURCC_HEVC) {
    MayaHello m;
    std::memset(&m, 0, sizeof m);
    m.proto_version = ver;
    m.n_codecs = n;
    for (auto &c : m.codecs) {
        c.fourcc = fourcc;
        c.max_w = w;
        c.max_h = h;
    }
    return m;
}
} // namespace

TEST(EvaluateHello, BadVersion) {
    EXPECT_EQ(evaluate_hello(hello(2, 1, 4096, 4096), 2944, 1840), HelloVerdict::BadVersion);
}

TEST(EvaluateHello, NoCodecs) {
    EXPECT_EQ(evaluate_hello(hello(MAYA_PROTO_VERSION, 0, 4096, 4096), 2944, 1840),
              HelloVerdict::NoHevc);
}

TEST(EvaluateHello, NoHevcOnlyAv1) {
    EXPECT_EQ(evaluate_hello(hello(MAYA_PROTO_VERSION, 1, 4096, 4096, MAYA_FOURCC_AV1), 2944, 1840),
              HelloVerdict::NoHevc);
}

TEST(EvaluateHello, TooLarge) {
    EXPECT_EQ(evaluate_hello(hello(MAYA_PROTO_VERSION, 1, 1920, 1080), 2944, 1840),
              HelloVerdict::TooLarge);
}

TEST(EvaluateHello, Ok) {
    EXPECT_EQ(evaluate_hello(hello(MAYA_PROTO_VERSION, 1, 4096, 4096), 2944, 1840),
              HelloVerdict::Ok);
}

TEST(EvaluateHello, HevcNotFirstEntry) {
    MayaHello m = hello(MAYA_PROTO_VERSION, 2, 4096, 4096);
    m.codecs[0].fourcc = MAYA_FOURCC_AVC;
    EXPECT_EQ(evaluate_hello(m, 2944, 1840), HelloVerdict::Ok);
}

TEST(EvaluateHello, OversizedNCodecsClamped) {
    MayaHello m = hello(MAYA_PROTO_VERSION, 200, 1920, 1080);
    EXPECT_EQ(evaluate_hello(m, 2944, 1840), HelloVerdict::TooLarge);
    MayaHello ok = hello(MAYA_PROTO_VERSION, 200, 4096, 4096);
    EXPECT_EQ(evaluate_hello(ok, 2944, 1840), HelloVerdict::Ok);
}
