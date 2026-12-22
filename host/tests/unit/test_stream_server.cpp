#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>

#include "rate_controller.hpp"
#include "stream_server.hpp"

using namespace maya;

namespace {
constexpr size_t kSndbuf = 196608;

UniqueFd connect_to(uint16_t port) {
    UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd.get(), reinterpret_cast<sockaddr *>(&a), sizeof a) != 0)
        return UniqueFd();
    return fd;
}

// Waits (bounded) for the peer to observe EOF. Returns true on EOF (read == 0) or reset.
bool peer_sees_eof(int fd) {
    timeval tv{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char c;
    ssize_t n = ::recv(fd, &c, 1, 0);
    return n == 0 || (n < 0 && errno == ECONNRESET);
}

std::unique_ptr<StreamServer> make(size_t sndbuf = kSndbuf) {
    auto r = StreamServer::create(0, 0, sndbuf);
    if (!r.ok()) {
        ADD_FAILURE() << r.error().message;
        std::abort(); // value() on an error is not defined
    }
    return std::move(r).value();
}

// What the kernel will actually grant: the request is capped at net.core.wmem_max (212992 on
// stock systems) before it is doubled.
int clamped_to_wmem_max(size_t requested) {
    std::ifstream f("/proc/sys/net/core/wmem_max");
    size_t max = 0;
    if (!(f >> max))
        return static_cast<int>(requested);
    return static_cast<int>(std::min(requested, max));
}
} // namespace

TEST(VideoSndbuf, TwoPCap) {
    EXPECT_EQ(video_sndbuf_bytes(make_rc_config(2944, 1840, LinkClass::Usb2)), 196608u);
    EXPECT_EQ(video_sndbuf_bytes(make_rc_config(2944, 1840, LinkClass::Usb3)), 512000u);
}

TEST(StreamServer, AcceptsOneClientPerChannel) {
    auto s = make();
    UniqueFd c1 = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c1);
    ASSERT_TRUE(s->poll_once(1000).ok());
    auto t = s->take(Channel::Video);
    ASSERT_TRUE(t.has_value());
    EXPECT_FALSE(s->take(Channel::Video).has_value());

    UniqueFd c2 = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c2);
    ASSERT_TRUE(s->poll_once(1000).ok());
    EXPECT_TRUE(peer_sees_eof(c2.get()));
    EXPECT_EQ(s->rejected(Channel::Video), 1u);
    EXPECT_EQ(s->rejected(Channel::Control), 0u);

    s->release(Channel::Video);
    UniqueFd c3 = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c3);
    ASSERT_TRUE(s->poll_once(1000).ok());
    EXPECT_TRUE(s->take(Channel::Video).has_value());
    EXPECT_EQ(s->rejected(Channel::Video), 1u);
}

// The kernel doubles the requested SO_SNDBUF and caps the request at net.core.wmem_max
// (the doubled value is then reported by getsockopt). So we assert only the portable
// bounds: reported >= min(requested, wmem_max) and reported <= 4 * requested.
TEST(StreamServer, ClientSocketOptions) {
    auto s = make();
    UniqueFd c = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c);
    ASSERT_TRUE(s->poll_once(1000).ok());
    auto t = s->take(Channel::Video);
    ASSERT_TRUE(t.has_value());
    int nodelay = 0, sndbuf = 0;
    socklen_t l = sizeof nodelay;
    ASSERT_EQ(::getsockopt(t->get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, &l), 0);
    EXPECT_EQ(nodelay, 1);
    l = sizeof sndbuf;
    ASSERT_EQ(::getsockopt(t->get(), SOL_SOCKET, SO_SNDBUF, &sndbuf, &l), 0);
    EXPECT_GE(sndbuf, clamped_to_wmem_max(kSndbuf));
    EXPECT_LE(sndbuf, static_cast<int>(4 * kSndbuf));
}

TEST(StreamServer, ControlSocketHasNoDelay) {
    auto s = make();
    UniqueFd c = connect_to(s->port(Channel::Control));
    ASSERT_TRUE(c);
    ASSERT_TRUE(s->poll_once(1000).ok());
    auto t = s->take(Channel::Control);
    ASSERT_TRUE(t.has_value());
    int nodelay = 0;
    socklen_t l = sizeof nodelay;
    ASSERT_EQ(::getsockopt(t->get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, &l), 0);
    EXPECT_EQ(nodelay, 1);
}

TEST(StreamServer, SetVideoSndbufAppliesToNextAccept) {
    auto s = make(kSndbuf);
    s->set_video_sndbuf(512000);
    UniqueFd c = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c);
    ASSERT_TRUE(s->poll_once(1000).ok());
    auto t = s->take(Channel::Video);
    ASSERT_TRUE(t.has_value());
    int sndbuf = 0;
    socklen_t l = sizeof sndbuf;
    ASSERT_EQ(::getsockopt(t->get(), SOL_SOCKET, SO_SNDBUF, &sndbuf, &l), 0);
    EXPECT_GE(sndbuf, clamped_to_wmem_max(512000));
}

TEST(StreamServer, ListenTwiceReportsPort) {
    auto s = make();
    uint16_t p = s->port(Channel::Video);
    auto r = StreamServer::create(p, 0, kSndbuf);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, EADDRINUSE);
    EXPECT_NE(r.error().message.find(std::to_string(p)), std::string::npos);
}

TEST(StreamServer, ChannelsIndependent) {
    auto s = make();
    UniqueFd v = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(v);
    ASSERT_TRUE(s->poll_once(1000).ok());
    ASSERT_TRUE(s->take(Channel::Video).has_value());
    UniqueFd c = connect_to(s->port(Channel::Control));
    ASSERT_TRUE(c);
    ASSERT_TRUE(s->poll_once(1000).ok());
    EXPECT_TRUE(s->take(Channel::Control).has_value());
    EXPECT_EQ(s->rejected(Channel::Control), 0u);
}

TEST(StreamServer, PollTimesOutWithoutClients) {
    auto s = make();
    EXPECT_TRUE(s->poll_once(10).ok());
    EXPECT_FALSE(s->take(Channel::Video).has_value());
}

TEST(StreamServer, FdExhaustionBacksOffInsteadOfSpinning) {
    auto s = make();
    UniqueFd c = connect_to(s->port(Channel::Video));
    ASSERT_TRUE(c);
    // No new descriptor can be opened while the limit is at the lowest free one.
    const int lowest_free = ::dup(0);
    ASSERT_GE(lowest_free, 0);
    ::close(lowest_free);
    rlimit old{};
    ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &old), 0);
    rlimit low = old;
    low.rlim_cur = static_cast<rlim_t>(lowest_free);
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &low), 0);
    const auto t0 = std::chrono::steady_clock::now();
    const bool polled = s->poll_once(1000).ok();
    const auto spent = std::chrono::steady_clock::now() - t0;
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &old), 0);
    EXPECT_TRUE(polled);
    EXPECT_GE(spent, std::chrono::milliseconds(90));
    EXPECT_FALSE(s->take(Channel::Video).has_value());
    ASSERT_TRUE(s->poll_once(1000).ok()); // the queued connection is accepted afterwards
    EXPECT_TRUE(s->take(Channel::Video).has_value());
}
