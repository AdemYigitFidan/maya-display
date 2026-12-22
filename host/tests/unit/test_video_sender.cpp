#include <gtest/gtest.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "maya_proto_codec.hpp"
#include "video_sender.hpp"

using namespace maya;

namespace {

struct Pair {
    UniqueFd a, b; // a: sender side, b: receiver side
};

Pair make_pair(int sndbuf = 0) {
    int sv[2];
    EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv), 0);
    Pair p{UniqueFd(sv[0]), UniqueFd(sv[1])};
    if (sndbuf > 0)
        ::setsockopt(p.a.get(), SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
    return p;
}

struct Msg {
    proto::MsgHeaderView hdr{};
    std::vector<uint8_t> payload;
};

class Receiver {
  public:
    explicit Receiver(int fd) : fd_(fd), scratch_(4u << 20), re_(scratch_) {}
    // Bounded wait for one message.
    bool next(Msg &out, int timeout_ms = 5000) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            proto::MessageView mv;
            if (re_.next(mv)) {
                out.hdr = mv.hdr;
                out.payload.assign(mv.payload.begin(), mv.payload.end());
                return true;
            }
            if (re_.error() != proto::ProtoError::None)
                return false;
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
            if (left <= 0)
                return false;
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(left)) <= 0)
                return false;
            auto area = re_.write_area();
            ssize_t n = ::recv(fd_, area.data(), area.size(), 0);
            if (n <= 0)
                return false;
            re_.commit(static_cast<size_t>(n));
        }
    }

  private:
    int fd_;
    std::vector<uint8_t> scratch_;
    proto::StreamReassembler re_;
};

template <class P> bool wait_for(P pred, int ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

std::vector<uint8_t> pattern(size_t n) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<uint8_t>((i * 131u + 7u) & 0xFF);
    return v;
}

EncodedFrame frame_of(const std::vector<uint8_t> &v, bool key = false, bool refine = false) {
    EncodedFrame f;
    f.data = std::span<const uint8_t>(v);
    f.keyframe = key;
    f.refinement = refine;
    return f;
}

} // namespace

TEST(VideoSender, ChunksNeverExceed64K) {
    std::mutex mu;
    std::vector<size_t> sizes;
    VideoSenderOptions o;
    o.writev_fn = [&](int fd, const iovec *iov, int cnt) -> ssize_t {
        size_t total = 0;
        for (int i = 0; i < cnt; ++i)
            total += iov[i].iov_len;
        {
            std::lock_guard<std::mutex> l(mu);
            sizes.push_back(total);
        }
        msghdr m{};
        m.msg_iov = const_cast<iovec *>(iov);
        m.msg_iovlen = static_cast<size_t>(cnt);
        return ::sendmsg(fd, &m, MSG_NOSIGNAL);
    };
    VideoSender s(std::move(o));
    auto p = make_pair();
    s.attach(std::move(p.a));
    auto data = pattern(300000);
    ASSERT_TRUE(s.try_submit(frame_of(data, true), 123456789ull, 42));
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.type, MAYA_MSG_VIDEO_AU);
    EXPECT_EQ(m.hdr.seq, 42u);
    EXPECT_EQ(m.hdr.t_capture_us, 123456789ull);
    EXPECT_EQ(m.hdr.flags, MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG);
    EXPECT_EQ(m.payload, data);
    std::lock_guard<std::mutex> l(mu);
    ASSERT_FALSE(sizes.empty());
    for (size_t sz : sizes)
        EXPECT_LE(sz, 65536u);
}

TEST(VideoSender, RefinementFlag) {
    VideoSender s{VideoSenderOptions{}};
    auto p = make_pair();
    s.attach(std::move(p.a));
    auto data = pattern(100);
    ASSERT_TRUE(s.try_submit(frame_of(data, false, true), 1, 1));
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.flags, MAYA_FLAG_REFINEMENT);
}

TEST(VideoSender, PartialWriteContinues) {
    std::atomic<bool> block_next{false};
    VideoSenderOptions o;
    o.writev_fn = [&](int fd, const iovec *iov, int cnt) -> ssize_t {
        if (block_next.exchange(false)) {
            errno = EAGAIN;
            return -1;
        }
        block_next = true;
        iovec one = iov[0];
        if (one.iov_len > 1000)
            one.iov_len = 1000;
        (void)cnt;
        msghdr m{};
        m.msg_iov = &one;
        m.msg_iovlen = 1;
        return ::sendmsg(fd, &m, MSG_NOSIGNAL);
    };
    VideoSender s(std::move(o));
    auto p = make_pair();
    s.attach(std::move(p.a));
    auto data = pattern(20000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 5, 9));
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.payload, data);
}

TEST(VideoSender, BusyThenIdleSignal) {
    std::atomic<int> idle{0};
    VideoSenderOptions o;
    o.on_idle = [&] { idle++; };
    VideoSender s(std::move(o));
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(1500000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    EXPECT_FALSE(s.try_submit(frame_of(data), 2, 2));
    EXPECT_EQ(s.stats().rejected_busy, 1u);
    EXPECT_EQ(idle.load(), 0);
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    ASSERT_TRUE(wait_for([&] { return idle.load() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(idle.load(), 1);
    EXPECT_TRUE(s.try_submit(frame_of(data), 3, 3));
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.seq, 3u);
}

TEST(VideoSender, OversizeRejectedNeverTruncated) {
    VideoSender s{VideoSenderOptions{}};
    auto p = make_pair();
    s.attach(std::move(p.a));
    std::vector<uint8_t> big((2u << 20) + 1, 0x5A);
    EXPECT_FALSE(s.try_submit(frame_of(big), 1, 1));
    EXPECT_EQ(s.stats().rejected_oversize, 1u);
    char c;
    EXPECT_EQ(::recv(p.b.get(), &c, 1, MSG_DONTWAIT), -1);
    EXPECT_EQ(errno, EAGAIN);
    std::vector<uint8_t> exact(2u << 20, 0x5A);
    EXPECT_TRUE(s.try_submit(frame_of(exact), 2, 2));
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.payload.size(), exact.size());
}

TEST(VideoSender, CopiesFrame) {
    VideoSender s{VideoSenderOptions{}};
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(400000);
    auto orig = data;
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    std::fill(data.begin(), data.end(), uint8_t{0xAA});
    Receiver r(p.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.payload, orig);
}

TEST(VideoSender, NoClientRejects) {
    VideoSender s{VideoSenderOptions{}};
    auto data = pattern(10);
    EXPECT_FALSE(s.try_submit(frame_of(data), 1, 1));
    EXPECT_EQ(s.stats().rejected_no_client, 1u);
}

TEST(VideoSender, PeerCloseMidFrameNoSigpipe) {
    std::atomic<int> disc{0};
    VideoSenderOptions o;
    o.on_disconnect = [&] { disc++; };
    VideoSender s(std::move(o));
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(1500000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    p.b.reset();
    ASSERT_TRUE(wait_for([&] { return disc.load() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(disc.load(), 1);
    EXPECT_EQ(s.stats().write_errors, 1u);
    EXPECT_FALSE(s.try_submit(frame_of(data), 2, 2));
}

TEST(VideoSender, StatsCounters) {
    VideoSender s{VideoSenderOptions{}};
    auto p = make_pair();
    s.attach(std::move(p.a));
    Receiver r(p.b.get());
    auto data = pattern(5000);
    for (uint32_t i = 0; i < 3; ++i) {
        ASSERT_TRUE(wait_for([&] { return s.try_submit(frame_of(data), i, i); }));
        Msg m;
        ASSERT_TRUE(r.next(m));
    }
    ASSERT_TRUE(wait_for([&] { return s.stats().frames == 3; }));
    auto st = s.stats();
    EXPECT_EQ(st.bytes, 3u * (5000u + 24u));
    EXPECT_GE(st.write_us_max, st.write_us_avg);
}

TEST(VideoSender, DestructorJoinsWhileWriteBlocked) {
    auto p = make_pair(8192);
    {
        VideoSender s{VideoSenderOptions{}};
        s.attach(std::move(p.a));
        auto data = pattern(1500000);
        ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } // must not hang
    SUCCEED();
}

TEST(VideoSender, DetachDuringFrameFreesSlot) {
    VideoSender s{VideoSenderOptions{}};
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(1500000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    s.detach();
    auto p2 = make_pair();
    s.attach(std::move(p2.a));
    ASSERT_TRUE(wait_for([&] { return s.try_submit(frame_of(data), 2, 2); }));
    Receiver r(p2.b.get());
    Msg m;
    ASSERT_TRUE(r.next(m));
    EXPECT_EQ(m.hdr.seq, 2u);
}

TEST(VideoSender, WaitIdleCompletesWhenPeerReads) {
    VideoSenderOptions o;
    VideoSender s(std::move(o));
    EXPECT_TRUE(s.wait_idle(0)); // nothing in flight
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(1500000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    EXPECT_FALSE(s.wait_idle(20)); // the peer has not read yet
    std::thread reader([&] {
        Receiver r(p.b.get());
        Msg m;
        EXPECT_TRUE(r.next(m));
    });
    EXPECT_TRUE(s.wait_idle(5000));
    reader.join();
    EXPECT_EQ(s.stats().frames, 1u);
}

TEST(VideoSender, WaitIdleTimesOutAgainstNonReadingPeer) {
    VideoSenderOptions o;
    VideoSender s(std::move(o));
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    auto data = pattern(1500000);
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(s.wait_idle(100));
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
            .count();
    EXPECT_GE(ms, 90);
    EXPECT_LT(ms, 1000);
    s.detach(); // abandoned frame: idle again
    EXPECT_TRUE(s.wait_idle(0));
}

TEST(VideoSender, PeerCloseWhileIdleReportsDisconnectOnce) {
    for (bool half : {false, true}) {
        std::atomic<int> disc{0};
        VideoSenderOptions o;
        o.on_disconnect = [&] { disc++; };
        VideoSender s(std::move(o));
        auto p = make_pair();
        s.attach(std::move(p.a));
        if (half)
            ::shutdown(p.b.get(), SHUT_WR);
        else
            p.b.reset();
        ASSERT_TRUE(wait_for([&] { return disc.load() == 1; })) << half;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_EQ(disc.load(), 1);
        auto data = pattern(10);
        EXPECT_FALSE(s.try_submit(frame_of(data), 1, 1));
        EXPECT_EQ(s.stats().rejected_no_client, 1u);
    }
}

TEST(VideoSender, AbandonedFrameDoesNotFireOnIdle) {
    std::atomic<int> idle{0}, disc{0};
    VideoSenderOptions o;
    o.on_idle = [&] { idle++; };
    o.on_disconnect = [&] { disc++; };
    VideoSender s(std::move(o));
    auto data = pattern(1500000);
    auto p = make_pair(8192);
    s.attach(std::move(p.a));
    ASSERT_TRUE(s.try_submit(frame_of(data), 1, 1));
    s.detach(); // abandoned by the owner
    auto p2 = make_pair(8192);
    s.attach(std::move(p2.a));
    ASSERT_TRUE(s.try_submit(frame_of(data), 2, 2));
    p2.b.reset(); // abandoned by the peer
    ASSERT_TRUE(wait_for([&] { return disc.load() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(idle.load(), 0);
}

TEST(VideoSender, WithoutEventfdItRefusesClientsAndStillJoins) {
    auto p = make_pair();
    const int lowest_free = ::dup(0);
    ASSERT_GE(lowest_free, 0);
    ::close(lowest_free);
    rlimit old{};
    ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &old), 0);
    rlimit low = old;
    low.rlim_cur = static_cast<rlim_t>(lowest_free);
    ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &low), 0);
    {
        VideoSender s{VideoSenderOptions{}};
        EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &old), 0);
        EXPECT_FALSE(s.ok());
        s.attach(std::move(p.a));
        auto data = pattern(10);
        EXPECT_FALSE(s.try_submit(frame_of(data), 1, 1));
    } // must not hang
}
