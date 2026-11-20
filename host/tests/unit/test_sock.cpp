#include <gtest/gtest.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <numeric>
#include <thread>
#include <vector>

#include "clock.hpp"
#include "maya_proto_codec.hpp"
#include "sock.hpp"

using namespace maya;
using namespace maya::tools;

namespace {
struct Pair {
    UniqueFd a, b;
    Pair() {
        int sv[2];
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
        a.reset(sv[0]);
        b.reset(sv[1]);
    }
};
} // namespace

TEST(Sock, SendMsgFramesAndChunks) {
    Pair p;
    std::vector<uint8_t> payload(200000);
    std::iota(payload.begin(), payload.end(), static_cast<uint8_t>(1));
    std::thread writer([&] {
        auto r =
            send_msg(p.a.get(), MAYA_MSG_VIDEO_AU, 7, 123456, MAYA_FLAG_KEYFRAME, payload, 4096);
        EXPECT_TRUE(r.ok());
        EXPECT_TRUE(send_msg(p.a.get(), MAYA_MSG_BYE, 8, 0, 0, {}, 4096).ok());
        p.a.reset();
    });
    std::vector<uint8_t> scratch(1 << 20);
    proto::StreamReassembler ra(scratch);
    proto::MessageView m;
    int got = 0;
    for (;;) {
        auto area = ra.write_area();
        ssize_t n = ::read(p.b.get(), area.data(), area.size());
        if (n <= 0)
            break;
        ra.commit(static_cast<std::size_t>(n));
        while (ra.next(m)) {
            if (got == 0) {
                EXPECT_EQ(m.hdr.type, MAYA_MSG_VIDEO_AU);
                EXPECT_EQ(m.hdr.seq, 7u);
                EXPECT_EQ(m.hdr.t_capture_us, 123456u);
                EXPECT_EQ(m.hdr.flags, MAYA_FLAG_KEYFRAME);
                ASSERT_EQ(m.payload.size(), payload.size());
                EXPECT_TRUE(std::equal(payload.begin(), payload.end(), m.payload.begin()));
            } else {
                EXPECT_EQ(m.hdr.type, MAYA_MSG_BYE);
                EXPECT_EQ(m.payload.size(), 0u);
            }
            ++got;
        }
    }
    writer.join();
    EXPECT_EQ(got, 2);
    EXPECT_EQ(ra.error(), proto::ProtoError::None);
}

TEST(Sock, WriteAllFailsOnClosedPeer) {
    Pair p;
    p.b.reset();
    ::signal(SIGPIPE, SIG_IGN);
    std::vector<uint8_t> d(1000, 1);
    EXPECT_FALSE(write_all(p.a.get(), d));
}

TEST(Sock, ListenAcceptConnectLoopback) {
    auto l = listen_tcp(37190);
    ASSERT_TRUE(l.ok()) << l.error().message;
    auto dup = listen_tcp(37190);
    EXPECT_FALSE(dup.ok()); // port busy -> clear error
    EXPECT_FALSE(dup.error().message.empty());
    std::thread t([&] {
        auto c = connect_tcp(37190, 2000);
        EXPECT_TRUE(c.ok());
        EXPECT_TRUE(set_nodelay(c.value().get()));
    });
    auto a = accept_one(l.value().get(), 2000);
    EXPECT_TRUE(a.ok());
    t.join();
}

TEST(Sock, AcceptTimeout) {
    auto l = listen_tcp(37191);
    ASSERT_TRUE(l.ok());
    auto a = accept_one(l.value().get(), 50);
    EXPECT_FALSE(a.ok());
}

TEST(Sock, ConnectTimeoutWhenNobodyListens) {
    auto c = connect_tcp(37192, 250);
    EXPECT_FALSE(c.ok());
}

TEST(Sock, WriteAllHonoursStopFlag) {
    int sv[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    UniqueFd a(sv[0]), b(sv[1]);
    int small = 4096;
    ::setsockopt(a.get(), SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    timeval tv{0, 100 * 1000};
    ::setsockopt(a.get(), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    ::signal(SIGPIPE, SIG_IGN);
    std::atomic<bool> stop{false};
    std::atomic<bool> returned{false};
    bool result = true;
    std::vector<uint8_t> big(8 << 20, 1);
    std::thread t([&] {
        result = write_all(a.get(), big, &stop);
        returned = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(returned.load()); // blocked: no reader
    stop = true;
    for (int i = 0; i < 40 && !returned.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_TRUE(returned.load());
    if (!returned.load())
        b.reset(); // unblock so join cannot hang
    t.join();
    EXPECT_FALSE(result);
}

TEST(Sock, ConnectHonoursDeadline) {
    const uint64_t t0 = now_us();
    auto c = connect_tcp(37193, 250);
    const uint64_t dt = now_us() - t0;
    ASSERT_FALSE(c.ok());
    EXPECT_LT(dt, 350000u);
    EXPECT_GE(dt, 240000u);
    EXPECT_FALSE(c.error().message.empty());
}
