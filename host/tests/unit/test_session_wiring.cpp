#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <optional>
#include <vector>

#include "frame_loop.hpp"
#include "session_wiring.hpp"

namespace maya {
namespace {

struct FakeLoop {
    std::vector<int> log; // 1 = busy(true), 0 = busy(false), 2 = request_idr
    void set_sender_busy(bool b) { log.push_back(b ? 1 : 0); }
    void request_idr() { log.push_back(2); }
};
struct FakeSender {
    bool accept = true;
    FakeLoop *loop = nullptr;
    int calls = 0;
    std::vector<int> loop_log_at_submit;
    uint32_t last_seq = 0;
    bool try_submit(const EncodedFrame &, uint64_t, uint32_t seq) {
        ++calls;
        last_seq = seq;
        loop_log_at_submit = loop->log;
        return accept;
    }
};

TEST(SubmitOrIdr, BusySetBeforeSubmitAndKeptOnAccept) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    IdrRetryGate gate;
    IdrDebt debt;
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, debt, 1000, EncodedFrame{}, 5, 42));
    EXPECT_EQ(snd.loop_log_at_submit, (std::vector<int>{1})); // busy was already set
    EXPECT_EQ(loop.log, (std::vector<int>{1}));               // never cleared, no IDR
    EXPECT_EQ(snd.last_seq, 42u);
}

TEST(SubmitOrIdr, RejectClearsBusyAndRequestsIdr) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    snd.accept = false;
    IdrRetryGate gate;
    IdrDebt debt;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000, EncodedFrame{}, 5, 1));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0, 2}));
}

TEST(SubmitOrIdr, GateDeniesSecondIdrWithinWindowButBusyStillCleared) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    snd.accept = false;
    IdrRetryGate gate;
    IdrDebt debt;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000, EncodedFrame{}, 5, 1));
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000 + 50'000, EncodedFrame{}, 5, 2));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0})); // gate denied: no IDR
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000 + 150'000, EncodedFrame{}, 5, 3));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0, 2})); // window elapsed
}

TEST(SubmitOrIdr, SuccessReArmsNothingItself) {
    // submit_or_idr never re-arms the gate itself: Session::on_encoded calls gate.on_success()
    // after a true return (its own gate, separate from the pipeline's error-hook gate).
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    IdrRetryGate gate;
    IdrDebt debt;
    snd.accept = false;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000, EncodedFrame{}, 5, 1));
    snd.accept = true;
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, debt, 1100, EncodedFrame{}, 5, 2));
    snd.accept = false;
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1200, EncodedFrame{}, 5, 3));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0})); // still inside the 100 ms window
}

EncodedFrame key_frame() {
    EncodedFrame f;
    f.keyframe = true;
    return f;
}

TEST(IdrDebt, RejectInsideGateWindowIsRememberedAndRequestedByTheNextFrame) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    IdrRetryGate gate;
    IdrDebt debt;
    snd.accept = false;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 1000, EncodedFrame{}, 5, 1));
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, debt, 2000, key_frame(), 5, 2)); // gate denies
    EXPECT_TRUE(debt.owed());
    snd.accept = true;
    loop.log.clear();
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, debt, 200'000, EncodedFrame{}, 5, 2));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 2})); // P accepted: the owed IDR is asked again
    EXPECT_TRUE(debt.owed());                      // only an accepted keyframe pays it
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, debt, 400'000, key_frame(), 5, 3));
    EXPECT_FALSE(debt.owed());
    loop.log.clear();
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, debt, 600'000, EncodedFrame{}, 5, 4));
    EXPECT_EQ(loop.log, (std::vector<int>{1})); // nothing owed, nothing requested
}

TEST(IdrDebt, NeverRequestsMoreOftenThanTheGateAllows) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    snd.accept = false;
    IdrRetryGate gate;
    IdrDebt debt;
    for (uint64_t i = 0; i < 100; ++i) // 100 rejects within 100 ms
        (void)submit_or_idr(loop, snd, gate, debt, 1000 + i * 999, EncodedFrame{}, 5, 1);
    EXPECT_EQ(std::count(loop.log.begin(), loop.log.end(), 2), 1);
}

TEST(IdrDebt, SessionRetryIsRateLimitedAndStopsWhenPaid) {
    IdrDebt debt;
    EXPECT_FALSE(debt.retry_due(1'000'000));
    debt.owe();
    EXPECT_TRUE(debt.retry_due(1'000'000));
    EXPECT_FALSE(debt.retry_due(1'000'000 + IdrDebt::kRetryGapUs - 1));
    EXPECT_TRUE(debt.retry_due(1'000'000 + IdrDebt::kRetryGapUs));
    debt.settle();
    EXPECT_FALSE(debt.retry_due(9'000'000));
}

TEST(SessionSender, BufferIsTwoMiBAndHoldsAFrameFarAboveTheRcCaps) {
    EXPECT_EQ(session_sender_options().buffer_bytes, 2u << 20);
    VideoSender s(session_sender_options());
    std::vector<uint8_t> big(kSenderBufferBytes, 0x11);
    EncodedFrame f;
    f.data = big;
    EXPECT_FALSE(s.try_submit(f, 1, 1)); // no client: rejected for that, not for its size
    EXPECT_EQ(s.stats().rejected_oversize, 0u);
    EXPECT_EQ(s.stats().rejected_no_client, 1u);
}

TEST(SessionSender, RejectCountersAreReportedSeparately) {
    EXPECT_EQ(format_rejects(1, 2, 3),
              "rejected=6 rejected_oversize=1 rejected_busy=2 rejected_no_client=3");
}

} // namespace
} // namespace maya

namespace maya {
namespace {

TEST(RestartPolicy, ThreeAttemptsThenGiveUp) {
    RestartPolicy p;
    p.on_started(0);
    auto a = p.on_death(1'000'000);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(*a, 1'500'000u);
    EXPECT_TRUE(p.on_death(1'600'000).has_value());
    EXPECT_TRUE(p.on_death(2'200'000).has_value());
    EXPECT_FALSE(p.on_death(2'800'000).has_value());
}

TEST(RestartPolicy, StableRunRefillsBudget) {
    RestartPolicy p;
    p.on_started(0);
    for (int i = 0; i < 3; ++i)
        ASSERT_TRUE(p.on_death(1000 + static_cast<uint64_t>(i)).has_value());
    EXPECT_FALSE(p.on_death(2000).has_value());
    p.on_started(3000);
    EXPECT_TRUE(p.on_death(3000 + RestartPolicy::kStableUs).has_value());
    EXPECT_EQ(p.attempts(), 1);
}

TEST(RestartPolicy, LongRunThenFailingRebuildsGiveUp) {
    RestartPolicy p;
    p.on_started(0);
    const uint64_t t = RestartPolicy::kStableUs + 1000;
    EXPECT_TRUE(p.on_death(t).has_value());              // run was stable: budget reset, attempt 1
    EXPECT_TRUE(p.on_death(t + 600'000).has_value());    // rebuild failed
    EXPECT_TRUE(p.on_death(t + 1'200'000).has_value());  // rebuild failed
    EXPECT_FALSE(p.on_death(t + 1'800'000).has_value()); // 4th: give up
}

TEST(RestartPolicy, ShortRunKeepsCounting) {
    RestartPolicy p;
    p.on_started(0);
    EXPECT_TRUE(p.on_death(1000).has_value());
    p.on_started(2000);
    EXPECT_TRUE(p.on_death(3000).has_value());
    p.on_started(4000);
    EXPECT_TRUE(p.on_death(5000).has_value());
    p.on_started(6000);
    EXPECT_FALSE(p.on_death(7000).has_value());
}

TEST(RestartPolicy, StableDeathRebuildStableDeathResetsOnce) {
    RestartPolicy p;
    p.on_started(0);
    const uint64_t s = RestartPolicy::kStableUs;
    EXPECT_TRUE(p.on_death(s).has_value());
    p.on_started(s + 500'000);
    EXPECT_TRUE(p.on_death(2 * s + 500'000).has_value()); // stable again: reset
    EXPECT_EQ(p.attempts(), 1);
}

TEST(StreamBackoff, HostFailureBacksOffAtOnceAndDoublesUpToTheCap) {
    StreamBackoff b;
    EXPECT_EQ(b.remaining_us(0), 0u);
    uint64_t now = 1'000'000;
    for (uint64_t s : {5u, 10u, 20u, 40u, 60u, 60u, 60u}) {
        b.on_stream_end(now, 0, true);
        EXPECT_EQ(b.remaining_us(now), s * 1'000'000u);
        EXPECT_EQ(b.remaining_us(now + s * 1'000'000u - 1), 1u);
        EXPECT_EQ(b.remaining_us(now + s * 1'000'000u), 0u);
        now += s * 1'000'000u;
    }
}

TEST(StreamBackoff, ThreeQuickClientClosesAreFreeAndTheFourthBacksOff) {
    StreamBackoff b;
    for (int i = 0; i < 3; ++i) {
        b.on_stream_end(0, 1'000'000, false);
        EXPECT_EQ(b.remaining_us(0), 0u) << i;
        EXPECT_EQ(b.strikes(), 0u);
    }
    b.on_stream_end(0, StreamBackoff::kStableUs - 1, false);
    EXPECT_EQ(b.remaining_us(0), StreamBackoff::kBaseUs);
    EXPECT_EQ(b.strikes(), 4u);
    b.on_stream_end(0, 0, false);
    EXPECT_EQ(b.remaining_us(0), 2 * StreamBackoff::kBaseUs);
}

TEST(StreamBackoff, LongStreamResetsBothCounts) {
    StreamBackoff b;
    for (int i = 0; i < 5; ++i)
        b.on_stream_end(0, 0, false);
    b.on_stream_end(100'000'000, StreamBackoff::kStableUs, false);
    EXPECT_EQ(b.remaining_us(100'000'000), 0u);
    for (int i = 0; i < 3; ++i) {
        b.on_stream_end(100'000'000, 0, false);
        EXPECT_EQ(b.remaining_us(100'000'000), 0u) << i;
    }
    for (int i = 0; i < 3; ++i)
        b.on_stream_end(200'000'000, 0, true);
    // A stable stream that then fails on the host side: the short delay again, not a grown one.
    b.on_stream_end(300'000'000, StreamBackoff::kStableUs, true);
    EXPECT_EQ(b.remaining_us(300'000'000), StreamBackoff::kBaseUs);
}

TEST(SessionEvents, StaleGenerationOrStreamIgnored) {
    EXPECT_TRUE(is_current(3, 2, 3, 2));
    EXPECT_FALSE(is_current(2, 2, 3, 2)); // old connection
    EXPECT_FALSE(is_current(3, 1, 3, 2)); // old (stopped) stream of this connection
}

// HELLO followed by ClientGone in ONE batch must still end in Teardown.
TEST(SessionEvents, EventAfterStateChangeIsKeptForNextState) {
    enum class K { Hello, Gone };
    std::deque<K> q{K::Hello, K::Gone};
    auto pop = [&]() -> std::optional<K> {
        if (q.empty())
            return std::nullopt;
        K k = q.front();
        q.pop_front();
        return k;
    };
    SessionFsm fsm(true);
    fsm.on(SEvent::ClientsConnected);
    ASSERT_EQ(fsm.state(), SState::Handshake);
    process_events(fsm, SState::Handshake, pop,
                   [&](K k) { fsm.on(k == K::Hello ? SEvent::HelloOk : SEvent::HelloRejected); });
    EXPECT_EQ(fsm.state(), SState::Streaming);
    ASSERT_EQ(q.size(), 1u); // ClientGone not dropped
    process_events(fsm, SState::Streaming, pop, [&](K) { fsm.on(SEvent::ClientGone); });
    EXPECT_EQ(fsm.state(), SState::Teardown);
}

TEST(FrameLoopExit, ReportedOnlyForSelfInitiatedErrors) {
    EXPECT_TRUE(should_report_exit(Err(ETIMEDOUT, "x"), false));
    EXPECT_FALSE(should_report_exit(Err(ETIMEDOUT, "x"), true));
    EXPECT_FALSE(should_report_exit(Ok(), false));
}

} // namespace
} // namespace maya
