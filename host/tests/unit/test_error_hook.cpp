#include <gtest/gtest.h>

#include <cerrno>
#include <cstdint>

#include "encode_pipeline.hpp"
#include "session_state.hpp"
#include "stream_pipeline.hpp"

namespace maya {
namespace {

struct FailConverter : IFrameConverter {
    bool fail = true;
    int calls = 0;
    Result<VASurfaceID> to_nv12(const CapturedFrame &) override {
        ++calls;
        if (fail)
            return Err(EIO, "convert");
        return Ok(static_cast<VASurfaceID>(7));
    }
    void on_evict(uint32_t) override {}
    ConvertTiming last_timing() const override { return {}; }
};

struct FakeEnc : IEncoder {
    std::vector<uint8_t> buf = std::vector<uint8_t>(500, 0);
    Result<void> configure(const EncoderConfig &) override { return Ok(); }
    Result<EncodedFrame> encode(VASurfaceID, const FrameParams &p) override {
        EncodedFrame f;
        f.data = buf;
        f.qp = p.qp;
        return Ok(f);
    }
    void request_idr() override {}
    bool idr_pending() const override { return false; }
};

struct HookTest : ::testing::Test {
    FailConverter conv;
    FakeEnc enc;
    RcConfig rc = make_rc_config(2944, 1840, LinkClass::Usb2);
    IdrRetryGate gate;
    uint64_t now = 1'000'000;
    int idr_calls = 0;
    EncodePipeline pipe{conv, enc, rc, 2944, 1840, wrap_on_encoded(gate, nullptr)};
    void SetUp() override {
        pipe.set_on_error(make_error_hook(gate, [this] { return now; }, [this] { ++idr_calls; }));
    }
    void frame() {
        CapturedFrame f{};
        f.src = {0, 0, 2944, 1840};
        f.t_vblank_us = now;
        (void)pipe.on_frame(f, FrameKind::Normal, false);
    }
};

TEST_F(HookTest, RequestsIdrOncePerFailureBurst) {
    for (int i = 0; i < 10; ++i) {
        frame();
        now += 10'000;
    }
    EXPECT_EQ(idr_calls, 1); // 10 failures within 100 ms
    now += 150'000;
    frame();
    EXPECT_EQ(idr_calls, 2);
}

TEST_F(HookTest, SuccessReArms) {
    frame();
    EXPECT_EQ(idr_calls, 1);
    now += 10'000;
    frame();
    EXPECT_EQ(idr_calls, 1); // gated
    conv.fail = false;
    now += 10'000;
    frame(); // success -> gate.on_success()
    conv.fail = true;
    now += 10'000;
    frame();
    EXPECT_EQ(idr_calls, 2); // allowed immediately
}

TEST_F(HookTest, NeverRecursesIntoPipeline) {
    // The hook must only call the injected request_idr, never drive the pipeline itself.
    bool idr_flag = false;
    auto hook = make_error_hook(gate, [this] { return now; }, [&] { idr_flag = true; });
    const int calls_before = conv.calls;
    const auto stats_before = pipe.stats();
    hook();
    EXPECT_TRUE(idr_flag);
    EXPECT_EQ(conv.calls, calls_before);
    EXPECT_EQ(pipe.stats().frames, stats_before.frames);
    EXPECT_EQ(pipe.stats().errors, stats_before.errors);
}

} // namespace
} // namespace maya
