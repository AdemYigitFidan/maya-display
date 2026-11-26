#include <gtest/gtest.h>

#include "core/latency_window.hpp"
#include "core/stats.hpp"

using namespace maya::client;

TEST(LatencyWindow, NearestRank) {
    LatencyWindow w;
    for (uint32_t i = 1; i <= 100; ++i)
        w.add(i);
    EXPECT_EQ(w.p50(), 68u); // window = 37..100
    EXPECT_EQ(w.p95(), 97u);
}

TEST(LatencyWindow, Empty) {
    LatencyWindow w;
    EXPECT_EQ(w.p50(), 0u);
    EXPECT_EQ(w.p95(), 0u);
}

TEST(LatencyWindow, PartialFill) {
    LatencyWindow w;
    w.add(30);
    w.add(10);
    w.add(20);
    EXPECT_EQ(w.p50(), 20u);
    EXPECT_EQ(w.p95(), 30u);
}

TEST(FrameSampleRing, KeepsLast32InOrder) {
    FrameSampleRing r;
    for (uint32_t i = 0; i < 40; ++i) {
        MayaFrameSample s{};
        s.seq = i;
        s.t_swap_us = i * 10;
        r.push(s);
    }
    MayaFrameSample out[32];
    uint32_t n = r.snapshot(out);
    ASSERT_EQ(n, 32u);
    EXPECT_EQ(out[0].seq, 8u);
    EXPECT_EQ(out[31].seq, 39u);
    EXPECT_EQ(out[31].t_swap_us, 390u);
}

TEST(FrameSampleRing, FewerThan32) {
    FrameSampleRing r;
    MayaFrameSample s{};
    s.seq = 5;
    r.push(s);
    MayaFrameSample out[32];
    EXPECT_EQ(r.snapshot(out), 1u);
    EXPECT_EQ(out[0].seq, 5u);
}

TEST(Stats, SnapshotFillsMayaStats) {
    Stats st;
    st.recv = 100;
    st.decoded = 99;
    st.rendered = 98;
    st.dropped = 2;
    for (uint32_t i = 1; i <= 10; ++i) {
        st.decode_us.add(i * 100);
        st.render_us.add(i * 10);
    }
    for (uint32_t i = 0; i < 50; ++i) {
        MayaFrameSample s{};
        s.seq = i;
        st.samples.push(s);
    }
    MayaStats m;
    st.snapshot(m, 1003);
    EXPECT_EQ(m.interval_ms, 1003u);
    EXPECT_EQ(m.frames_recv, 100u);
    EXPECT_EQ(m.frames_decoded, 99u);
    EXPECT_EQ(m.frames_rendered, 98u);
    EXPECT_EQ(m.frames_dropped, 2u);
    EXPECT_EQ(m.decode_us_p50, 500u);
    EXPECT_EQ(m.decode_us_p95, 1000u);
    EXPECT_EQ(m.render_us_p50, 50u);
    EXPECT_EQ(m.render_us_p95, 100u);
    EXPECT_EQ(m.n_samples, 32u);
    EXPECT_EQ(m.samples[31].seq, 49u);
}

TEST(Stats, TraceSlotSeqMismatchRejected) {
    Stats s;
    s.trace[5].seq.store(5, std::memory_order_relaxed);
    s.trace[5].t_recv.store(100, std::memory_order_release);
    EXPECT_TRUE(trace_matches(s.trace[5], 5));
    EXPECT_FALSE(trace_matches(s.trace[5], 5 + 64)); // same slot, newer sequence
    EXPECT_FALSE(trace_matches(s.trace[6], 6));      // never written (t_recv == 0)
}
