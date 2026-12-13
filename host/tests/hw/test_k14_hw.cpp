// HwK14.*: the K-14 path of the in-process StreamPipeline (label "hw"): a busy sender stops
// capture but FB changes keep being counted, an IDR request yields a keyframe, refinement follows
// a scroll, and no encoded frame is ever lost between the encoder and on_encoded. The "stuck
// sender" is simulated by calling FrameLoop::set_sender_busy() by hand.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

#include "gpu_clock_boost.hpp"
#include "hw_common.hpp"
#include "stream_pipeline.hpp"
#include "va_context.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

class HwK14 : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
        auto v = VaContext::open(env->drm->render_node_path());
        ASSERT_TRUE(v.ok()) << v.error().message;
        va = std::make_unique<VaContext>(std::move(v).value());
        gov = std::make_unique<ClockBoostGovernor>(*env->drm, BoostPolicy::Off);
        cfg.connector = hw::connector_name();
        hw::Activity::stop_stale();
        ASSERT_TRUE(env->out->enable().ok());
        ASSERT_TRUE(env->out->set_tearfree(true).ok());
        std::this_thread::sleep_for(1500ms);
        ASSERT_TRUE(env->wait_output_enabled(5000)); // activity starts only after this
    }
    void TearDown() override {
        activity.stop();
        if (sp)
            sp->stop();
        sp.reset();
    }

    // Builds and starts the pipeline; on_encoded counts frames and records keyframe/refinement.
    void start_pipeline() {
        auto m = env->out->current_mode();
        ASSERT_TRUE(m.ok()) << m.error().message;
        StreamEnv se{*env->drm, *env->out, *va, *gov, env->req.c, env->ev.c, cfg};
        StreamHooks hooks;
        hooks.on_encoded = [this](const EncodedFrame &f, const FrameRecord &) {
            if (f.keyframe)
                keyframes.fetch_add(1);
            if (f.refinement)
                refinements.fetch_add(1);
            encoded.fetch_add(1);
        };
        auto p = StreamPipeline::build(se, m.value(), LinkClass::Usb2, std::move(hooks));
        ASSERT_TRUE(p.ok()) << p.error().message;
        sp = std::move(p).value();
        auto st = sp->start();
        ASSERT_TRUE(st.ok()) << st.error().message;
    }

    // Declaration order = reverse destruction: pipeline and governor before the env guard.
    std::unique_ptr<hw::Env> env;
    std::unique_ptr<VaContext> va;
    std::unique_ptr<ClockBoostGovernor> gov;
    Config cfg;
    std::unique_ptr<StreamPipeline> sp;
    hw::Activity activity;
    std::atomic<uint64_t> encoded{0}, keyframes{0}, refinements{0};
};

TEST_F(HwK14, BusyStopsCaptureWhileFbChangesContinue) {
    ASSERT_TRUE(activity.start("scroll"));
    start_pipeline();
    ASSERT_NE(sp, nullptr);
    std::this_thread::sleep_for(1s); // streaming steadily

    sp->loop().set_sender_busy(true);
    std::this_thread::sleep_for(300ms); // at most one on_frame after the request
    const LoopStats a = sp->loop().stats();
    std::this_thread::sleep_for(2s);
    const LoopStats b = sp->loop().stats();
    EXPECT_EQ(b.frames_captured, a.frames_captured)
        << "capture continued while the sender was busy";
    EXPECT_GE(b.fb_changes - a.fb_changes, 60u) << "FB changes must keep being counted";

    // Release after the screen settled: exactly one catch-up capture. The pacer's refinement
    // capture comes refine_after_us = 150 ms after the last frame, so the catch-up (immediate
    // on release) is polled for up to 120 ms and counted before the refinement can arrive
    // (30 ms margin; a loaded desktop can still make this flaky).
    activity.stop();
    std::this_thread::sleep_for(500ms);
    const LoopStats c = sp->loop().stats();
    sp->loop().set_sender_busy(false);
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < 120ms &&
           sp->loop().stats().frames_captured == c.frames_captured)
        std::this_thread::sleep_for(2ms);
    const LoopStats d = sp->loop().stats();
    EXPECT_EQ(d.frames_captured - c.frames_captured, 1u) << "expected exactly one catch-up capture";
}

TEST_F(HwK14, IdrRequestYieldsKeyframe) {
    ASSERT_TRUE(activity.start("scroll"));
    start_pipeline();
    ASSERT_NE(sp, nullptr);
    std::this_thread::sleep_for(1s);
    const uint64_t k0 = keyframes.load();
    const uint64_t e0 = encoded.load();
    sp->loop().request_idr();
    for (int i = 0; i < 100 && keyframes.load() == k0; ++i)
        std::this_thread::sleep_for(20ms);
    EXPECT_GT(keyframes.load(), k0) << "no keyframe within 2 s of request_idr()";
    // A frame already in flight may precede it, but the IDR must arrive within a few frames.
    EXPECT_LE(encoded.load() - e0, 4u + 120u / 10u);
}

TEST_F(HwK14, RefinementAfterScrollStops) {
    ASSERT_TRUE(activity.start("scroll"));
    start_pipeline();
    ASSERT_NE(sp, nullptr);
    std::this_thread::sleep_for(1500ms);
    activity.stop();
    // Let the last scroll frames pass, then count refinements from a clean baseline.
    const uint64_t r0 = refinements.load();
    const auto t0 = std::chrono::steady_clock::now();
    bool got = false;
    while (std::chrono::steady_clock::now() - t0 < 600ms) {
        if (refinements.load() > r0) {
            got = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_TRUE(got) << "no refinement frame within 600 ms of the activity stopping";
}

TEST_F(HwK14, NoEncodedFrameDropped) {
    ASSERT_TRUE(activity.start("scroll"));
    start_pipeline();
    ASSERT_NE(sp, nullptr);
    std::this_thread::sleep_for(3s);
    sp->loop().request_idr();
    std::this_thread::sleep_for(2s);
    activity.stop();
    std::this_thread::sleep_for(500ms);
    sp->stop(); // PipelineStats may only be read while the loop is stopped
    const PipelineStats ps = sp->pipeline().stats();
    EXPECT_GT(ps.frames, 100u);
    EXPECT_EQ(ps.errors, 0u);
    EXPECT_EQ(ps.frames, encoded.load()) << "PipelineStats.frames != on_encoded calls";
}

} // namespace
} // namespace maya
