#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "core/au_pool.hpp"
#include "core/clock.hpp"
#include "core/event.hpp"
#include "maya_proto_codec.hpp"
#include "net_reader.hpp"

using namespace maya::client;
namespace proto = maya::proto;

namespace {

constexpr uint16_t kVideoPort = 37283;
constexpr uint16_t kControlPort = 37284;

int listen_on(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(port);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(fd, 4) != 0) {
    ADD_FAILURE() << "listen failed on " << port;
    close(fd);
    return -1;
  }
  return fd;
}

// Accept with timeout; returns -1 on timeout.
int accept_to(int lfd, int ms) {
  pollfd p{lfd, POLLIN, 0};
  if (poll(&p, 1, ms) <= 0) return -1;
  return accept(lfd, nullptr, nullptr);
}

bool send_all(int fd, const void* d, size_t n) {
  const uint8_t* p = static_cast<const uint8_t*>(d);
  while (n) {
    ssize_t r = ::send(fd, p, n, MSG_NOSIGNAL);
    if (r <= 0) return false;
    p += r;
    n -= static_cast<size_t>(r);
  }
  return true;
}

bool send_msg(int fd, uint8_t type, uint32_t len, uint32_t seq, uint64_t t, uint32_t flags,
              const uint8_t* payload, size_t payload_n) {
  auto h = proto::encode_header(type, len, seq, t, flags);
  return send_all(fd, h.data(), h.size()) && (payload_n == 0 || send_all(fd, payload, payload_n));
}

// Reads exactly n bytes with a total timeout.
bool recv_exact(int fd, void* d, size_t n, int ms) {
  uint8_t* p = static_cast<uint8_t*>(d);
  const uint64_t deadline = now_us() + static_cast<uint64_t>(ms) * 1000;
  while (n) {
    int rem = static_cast<int>((deadline > now_us() ? deadline - now_us() : 0) / 1000);
    pollfd pf{fd, POLLIN, 0};
    if (poll(&pf, 1, rem) <= 0) return false;
    ssize_t r = ::recv(fd, p, n, 0);
    if (r <= 0) return false;
    p += r;
    n -= static_cast<size_t>(r);
  }
  return true;
}

std::vector<uint8_t> pattern(uint32_t n, uint32_t salt) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>((i * 131u + salt * 7u) & 0xFF);
  return v;
}

struct Cb : NetCallbacks {
  std::mutex m;
  std::condition_variable cv;
  std::vector<char> events;  // 'C' connected, 'D' disconnected
  std::vector<uint8_t> ctl_types;
  std::atomic<int> ticks{0};
  void on_connected() override { push('C'); }
  void on_disconnected() override { push('D'); }
  void on_control_message(const proto::MessageView& v) override {
    std::lock_guard<std::mutex> l(m);
    ctl_types.push_back(v.hdr.type);
    cv.notify_all();
  }
  void on_tick(uint64_t) override { ticks++; }
  void push(char c) {
    std::lock_guard<std::mutex> l(m);
    events.push_back(c);
    cv.notify_all();
  }
  template <class P> bool wait(int ms, P pred) {
    std::unique_lock<std::mutex> l(m);
    return cv.wait_for(l, std::chrono::milliseconds(ms), pred);
  }
  int count(char c) {
    std::lock_guard<std::mutex> l(m);
    int n = 0;
    for (char e : events) n += e == c;
    return n;
  }
};

NetConfig test_cfg() {
  NetConfig c;
  c.video_port = kVideoPort;
  c.control_port = kControlPort;
  c.retry_ms = 50;
  return c;
}

struct Fixture {
  int lv = -1, lc = -1;
  void listen_both() {
    lv = listen_on(kVideoPort);
    lc = listen_on(kControlPort);
  }
  ~Fixture() {
    if (lv >= 0) close(lv);
    if (lc >= 0) close(lc);
  }
};

bool pop_wait(AuQueue& q, Event& ev, AuSlot*& out, int ms) {
  const uint64_t deadline = now_us() + static_cast<uint64_t>(ms) * 1000;
  for (;;) {
    if (q.try_pop(out)) return true;
    int rem = static_cast<int>((deadline > now_us() ? deadline - now_us() : 0) / 1000);
    if (rem == 0) return false;
    ev.wait_for_ms(rem);
  }
}

}  // namespace

TEST(NetReader, DeliversAusInOrder) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 2u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  std::atomic<uint32_t> recv_counter{0};
  NetConfig cfg = test_cfg();
  cfg.recv_counter = &recv_counter;
  NetReader r(pool, q, ev, cb, cfg);
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  const uint32_t sizes[10] = {1000, 5, 70000, 24, 300000, 1, 2048, 99999, 4096, 12345};
  std::thread srv([&] {
    for (uint32_t i = 0; i < 10; ++i) {
      auto p = pattern(sizes[i], i);
      uint32_t fl = i == 0 ? (MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG) : 0;
      if (!send_msg(vs, MAYA_MSG_VIDEO_AU, sizes[i], i, 1000 + i * 17, fl, p.data(), p.size())) return;
    }
  });
  uint64_t last_recv = 0;
  for (uint32_t i = 0; i < 10; ++i) {
    AuSlot* s = nullptr;
    ASSERT_TRUE(pop_wait(q, ev, s, 3000)) << "AU " << i;
    EXPECT_EQ(s->seq, i);
    EXPECT_EQ(s->size, sizes[i]);
    EXPECT_EQ(s->flags, i == 0 ? (MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG) : 0u);
    EXPECT_EQ(s->t_capture_us, 1000u + i * 17);
    EXPECT_GT(s->t_recv_us, 0u);
    EXPECT_GE(s->t_recv_us, last_recv);
    last_recv = s->t_recv_us;
    auto p = pattern(sizes[i], i);
    EXPECT_EQ(std::memcmp(s->data, p.data(), sizes[i]), 0);
    pool.release(s);
  }
  srv.join();
  EXPECT_EQ(r.aus_received.load(), 10u);
  EXPECT_EQ(recv_counter.load(), 10u);
  EXPECT_EQ(r.seq_gaps.load(), 0u);
  r.stop();
  close(vs);
  close(cs);
}

TEST(NetReader, ControlMessagesAndSend) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  ASSERT_TRUE(cb.wait(2000, [&] { return !cb.events.empty(); }));
  EXPECT_EQ(cb.count('C'), 1);
  MayaPing ping{};
  ASSERT_TRUE(send_msg(cs, MAYA_MSG_PING, sizeof ping, 0, 0, 0,
                       reinterpret_cast<uint8_t*>(&ping), sizeof ping));
  ASSERT_TRUE(cb.wait(2000, [&] { return !cb.ctl_types.empty(); }));
  EXPECT_EQ(cb.ctl_types[0], 0x30);
  EXPECT_GT(cb.ticks.load(), 0);

  MayaPong pong{};
  for (uint32_t i = 0; i < 2; ++i) {
    ASSERT_TRUE(r.send(MAYA_MSG_PONG, {reinterpret_cast<uint8_t*>(&pong), sizeof pong}));
    uint8_t hb[24];
    ASSERT_TRUE(recv_exact(cs, hb, 24, 2000));
    proto::MsgHeaderView h;
    ASSERT_TRUE(proto::decode_header(std::span<const uint8_t, 24>(hb, 24), h));
    EXPECT_EQ(h.type, MAYA_MSG_PONG);
    EXPECT_EQ(h.seq, i);
    EXPECT_EQ(h.len, sizeof pong);
    std::vector<uint8_t> pl(h.len);
    ASSERT_TRUE(recv_exact(cs, pl.data(), pl.size(), 2000));
  }
  EXPECT_EQ(cb.count('C'), 1);
  r.stop();
  close(vs);
  close(cs);
}

TEST(NetReader, ReconnectsAfterServerClose) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  ASSERT_TRUE(cb.wait(2000, [&] { return cb.events.size() >= 1; }));
  close(vs);
  close(cs);
  ASSERT_TRUE(cb.wait(2000, [&] { return cb.events.size() >= 2; }));
  int vs2 = accept_to(f.lv, 2000), cs2 = accept_to(f.lc, 2000);
  ASSERT_GE(vs2, 0);
  ASSERT_GE(cs2, 0);
  ASSERT_TRUE(cb.wait(2000, [&] { return cb.events.size() >= 3; }));
  {
    std::lock_guard<std::mutex> l(cb.m);
    EXPECT_EQ(cb.events[0], 'C');
    EXPECT_EQ(cb.events[1], 'D');
    EXPECT_EQ(cb.events[2], 'C');
  }
  // Control sequence restarts on the new connection.
  MayaPong pong{};
  ASSERT_TRUE(r.send(MAYA_MSG_PONG, {reinterpret_cast<uint8_t*>(&pong), sizeof pong}));
  uint8_t hb[24];
  ASSERT_TRUE(recv_exact(cs2, hb, 24, 2000));
  proto::MsgHeaderView h;
  ASSERT_TRUE(proto::decode_header(std::span<const uint8_t, 24>(hb, 24), h));
  EXPECT_EQ(h.seq, 0u);
  r.stop();
  close(vs2);
  close(cs2);
}

TEST(NetReader, RetriesWhileNoServer) {
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  Fixture f;
  f.listen_both();
  ASSERT_TRUE(cb.wait(1500, [&] { return !cb.events.empty(); }));
  EXPECT_EQ(cb.events[0], 'C');
  int vs = accept_to(f.lv, 1000), cs = accept_to(f.lc, 1000);
  EXPECT_GE(vs, 0);
  EXPECT_GE(cs, 0);
  r.stop();
  if (vs >= 0) close(vs);
  if (cs >= 0) close(cs);
}

TEST(NetReader, OversizeAuIsProtocolError) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 2u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  ASSERT_TRUE(cb.wait(2000, [&] { return cb.events.size() >= 1; }));
  // Hold every slot: the oversize check must not need a free slot (and must never release one
  // from the reader thread, which would be a second producer on the pool's free list).
  AuSlot* held[4] = {};
  for (auto& h : held) {
    h = pool.try_acquire();
    ASSERT_NE(h, nullptr);
  }
  EXPECT_EQ(pool.slot_bytes(), 2u << 20);
  // Header says 2 MiB + 1; send the payload too so the reassembler completes the message.
  auto big = pattern(2097153, 1);
  send_msg(vs, MAYA_MSG_VIDEO_AU, 2097153, 0, 0, 0, big.data(), big.size());
  ASSERT_TRUE(cb.wait(3000, [&] { return cb.events.size() >= 2; }));
  close(vs);
  close(cs);
  EXPECT_EQ(pool.try_acquire(), nullptr); // nothing was released behind our back
  for (auto* h : held) pool.release(h);

  // Next session works.
  int vs2 = accept_to(f.lv, 2000), cs2 = accept_to(f.lc, 2000);
  ASSERT_GE(vs2, 0);
  ASSERT_GE(cs2, 0);
  auto p = pattern(1234, 3);
  ASSERT_TRUE(send_msg(vs2, MAYA_MSG_VIDEO_AU, 1234, 0, 5, 0, p.data(), p.size()));
  AuSlot* s = nullptr;
  ASSERT_TRUE(pop_wait(q, ev, s, 3000));
  EXPECT_EQ(s->size, 1234u);
  pool.release(s);
  r.stop();
  close(vs2);
  close(cs2);
}

TEST(NetReader, BackpressureWhenPoolExhausted) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  std::thread srv([&] {
    for (uint32_t i = 0; i < 6; ++i) {
      auto p = pattern(4000 + i, i);
      if (!send_msg(vs, MAYA_MSG_VIDEO_AU, static_cast<uint32_t>(p.size()), i, i, 0, p.data(), p.size())) return;
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  EXPECT_EQ(r.aus_received.load(), 4u);
  AuSlot* s[6] = {};
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(q.try_pop(s[i]));
    EXPECT_EQ(s[i]->seq, static_cast<uint32_t>(i));
  }
  AuSlot* none = nullptr;
  EXPECT_FALSE(q.try_pop(none));
  pool.release(s[0]);
  ASSERT_TRUE(pop_wait(q, ev, s[4], 2000));
  EXPECT_EQ(s[4]->seq, 4u);
  pool.release(s[1]);
  ASSERT_TRUE(pop_wait(q, ev, s[5], 2000));
  EXPECT_EQ(s[5]->seq, 5u);
  auto p5 = pattern(4005, 5);
  EXPECT_EQ(std::memcmp(s[5]->data, p5.data(), 4005), 0);
  EXPECT_EQ(r.seq_gaps.load(), 0u);
  srv.join();
  r.stop();
  close(vs);
  close(cs);
}

TEST(NetReader, StopIsPromptAndIdempotent) {
  Fixture f;
  f.listen_both();
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetReader r(pool, q, ev, cb, test_cfg());
  r.start();
  int vs = accept_to(f.lv, 3000), cs = accept_to(f.lc, 3000);
  ASSERT_GE(vs, 0);
  ASSERT_GE(cs, 0);
  ASSERT_TRUE(cb.wait(2000, [&] { return !cb.events.empty(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // reader is blocked in recv
  const uint64_t t0 = now_us();
  r.stop();
  EXPECT_LT(now_us() - t0, 500'000u);
  r.stop();
  close(vs);
  close(cs);
}

TEST(NetReader, StopWhileNoServerIsPrompt) {
  AuPool pool(4, 1u << 20);
  AuQueue q;
  Event ev;
  Cb cb;
  NetConfig c = test_cfg();
  c.retry_ms = 1000;
  NetReader r(pool, q, ev, cb, c);
  r.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const uint64_t t0 = now_us();
  r.stop();
  EXPECT_LT(now_us() - t0, 500'000u);
}
