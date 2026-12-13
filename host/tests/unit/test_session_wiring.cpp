#include <gtest/gtest.h>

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
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, 1000, EncodedFrame{}, 5, 42));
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
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1000, EncodedFrame{}, 5, 1));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0, 2}));
}

TEST(SubmitOrIdr, GateDeniesSecondIdrWithinWindowButBusyStillCleared) {
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    snd.accept = false;
    IdrRetryGate gate;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1000, EncodedFrame{}, 5, 1));
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1000 + 50'000, EncodedFrame{}, 5, 2));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0})); // gate denied: no IDR
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1000 + 150'000, EncodedFrame{}, 5, 3));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0, 2})); // window elapsed
}

TEST(SubmitOrIdr, SuccessReArmsNothingItself) {
    // submit_or_idr never re-arms the gate itself: Session::on_encoded calls gate.on_success()
    // after a true return (its own gate, separate from the pipeline's error-hook gate).
    FakeLoop loop;
    FakeSender snd;
    snd.loop = &loop;
    IdrRetryGate gate;
    snd.accept = false;
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1000, EncodedFrame{}, 5, 1));
    snd.accept = true;
    EXPECT_TRUE(submit_or_idr(loop, snd, gate, 1100, EncodedFrame{}, 5, 2));
    snd.accept = false;
    loop.log.clear();
    EXPECT_FALSE(submit_or_idr(loop, snd, gate, 1200, EncodedFrame{}, 5, 3));
    EXPECT_EQ(loop.log, (std::vector<int>{1, 0})); // still inside the 100 ms window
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
