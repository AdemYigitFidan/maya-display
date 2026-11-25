#include <gtest/gtest.h>

#include <algorithm>
#include <thread>

#include "core/au_pool.hpp"
#include "core/clock.hpp"
#include "core/event.hpp"
#include "core/spsc_queue.hpp"

using namespace maya::client;

TEST(SpscQueue, PushPopOrderAndCapacity) {
  SpscQueue<int, 4> q;
  int v = -1;
  EXPECT_FALSE(q.try_pop(v));
  for (int i = 0; i < 4; ++i) EXPECT_TRUE(q.try_push(i));
  EXPECT_FALSE(q.try_push(99));
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(q.try_pop(v));
    EXPECT_EQ(v, i);
  }
  EXPECT_FALSE(q.try_pop(v));
  // Wrap-around after the counters passed N.
  for (int round = 0; round < 10; ++round) {
    EXPECT_TRUE(q.try_push(round));
    ASSERT_TRUE(q.try_pop(v));
    EXPECT_EQ(v, round);
  }
}

TEST(SpscQueue, TwoThreadsNoLossNoReorder) {
  constexpr int kCount = 100000;
  SpscQueue<int, 64> q;
  std::thread prod([&] {
    const uint64_t deadline = now_us() + 20'000'000;
    for (int i = 0; i < kCount;) {
      if (q.try_push(i)) ++i;
      else if (now_us() > deadline) return;
      else std::this_thread::yield();
    }
  });
  int next = 0;
  const uint64_t deadline = now_us() + 20'000'000;
  while (next < kCount && now_us() < deadline) {
    int v;
    if (q.try_pop(v)) {
      ASSERT_EQ(v, next);
      ++next;
    } else {
      std::this_thread::yield();
    }
  }
  prod.join();
  EXPECT_EQ(next, kCount);
}

TEST(Event, SignalBeforeWaitDoesNotBlock) {
  Event e;
  e.signal();
  const uint64_t t0 = now_us();
  EXPECT_TRUE(e.wait_for_ms(1000));
  EXPECT_LT(now_us() - t0, 200'000u);
  EXPECT_FALSE(e.wait_for_ms(0));  // consumed
}

TEST(Event, WaitTimesOut) {
  Event e;
  const uint64_t t0 = now_us();
  EXPECT_FALSE(e.wait_for_ms(20));
  const uint64_t dt = now_us() - t0;
  EXPECT_GE(dt, 15'000u);
  EXPECT_LT(dt, 500'000u);
}

TEST(Event, SignalWakesWaiter) {
  Event e;
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    e.signal();
  });
  const uint64_t t0 = now_us();
  EXPECT_TRUE(e.wait_for_ms(2000));
  EXPECT_LT(now_us() - t0, 1'000'000u);
  t.join();
}

TEST(AuPool, AcquireReleaseCycle) {
  constexpr size_t kBytes = 2u << 20;
  AuPool pool(4, kBytes);
  AuSlot* s[4];
  for (auto& p : s) {
    p = pool.try_acquire();
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->cap, 2097152u);
    ASSERT_NE(p->data, nullptr);
  }
  for (int i = 0; i < 4; ++i)
    for (int j = i + 1; j < 4; ++j) {
      EXPECT_NE(s[i], s[j]);
      const uint8_t *a = s[i]->data, *b = s[j]->data;
      EXPECT_TRUE(a + kBytes <= b || b + kBytes <= a);
    }
  EXPECT_EQ(pool.try_acquire(), nullptr);
  pool.release(s[2]);
  EXPECT_EQ(pool.try_acquire(), s[2]);
  EXPECT_EQ(pool.try_acquire(), nullptr);
}

TEST(AuPool, AcquireWaitTimesOutAndWakes) {
  AuPool pool(1, 1024);
  AuSlot* a = pool.try_acquire();
  ASSERT_NE(a, nullptr);
  const uint64_t t0 = now_us();
  EXPECT_EQ(pool.acquire_wait(30), nullptr);
  EXPECT_GE(now_us() - t0, 25'000u);
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pool.release(a);
  });
  EXPECT_EQ(pool.acquire_wait(2000), a);
  t.join();
}
