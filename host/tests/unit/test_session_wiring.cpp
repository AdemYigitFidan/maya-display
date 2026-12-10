#include <gtest/gtest.h>

#include <vector>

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
    // The success re-arm lives in wrap_on_encoded; submit_or_idr must not touch the gate on accept.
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
