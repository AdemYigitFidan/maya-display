// Hardware tests (label "hw"): need the real AMD GPU + X11 session. Run with
// `ctest --preset debug-hw`. Each test leaves the virtual output OFF.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "clock.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

class HwFixture : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
    }

    // enable + TearFree on + settle; returns the active mode.
    Mode bring_up() {
        auto e = env->out->enable();
        EXPECT_TRUE(e.ok()) << (e.ok() ? "" : e.error().message);
        auto t = env->out->set_tearfree(true);
        EXPECT_TRUE(t.ok()) << (t.ok() ? "" : t.error().message);
        std::this_thread::sleep_for(1500ms);
        auto rp = env->resolve_path(); // only valid once the output is active
        EXPECT_TRUE(rp.ok()) << (rp.ok() ? "" : rp.error().message);
        auto m = env->out->current_mode();
        EXPECT_TRUE(m.ok()) << (m.ok() ? "" : m.error().message);
        return m.ok() ? m.value() : Mode{};
    }

    std::unique_ptr<hw::Env> env;
};

class HwVirtualOutput : public HwFixture {};
class HwCapture : public HwFixture {};

TEST_F(HwVirtualOutput, EnableDisableFiveCycles) {
    for (int i = 0; i < 5; ++i) {
        SCOPED_TRACE("cycle " + std::to_string(i));
        auto e = env->out->enable();
        ASSERT_TRUE(e.ok()) << e.error().message;
        EXPECT_TRUE(env->out->connected());
        auto modes = env->out->modes();
        ASSERT_TRUE(modes.ok()) << modes.error().message;
        const bool has = std::any_of(modes.value().begin(), modes.value().end(), [](const Mode &m) {
            return m.width == 2944 && m.height == 1840;
        });
        EXPECT_TRUE(has) << "2944x1840 missing from the mode list";
        auto t = env->out->set_tearfree(true);
        EXPECT_TRUE(t.ok()) << (t.ok() ? "" : t.error().message);
        auto d = env->out->disable();
        ASSERT_TRUE(d.ok()) << d.error().message;
        EXPECT_FALSE(env->out->connected());
    }
    EXPECT_FALSE(env->out->connected());
}

TEST_F(HwVirtualOutput, CaptureAfterDisableFailsCleanly) {
    const int fds_start = hw::count_fds();
    const Mode m = bring_up();
    ASSERT_GT(m.width, 0);
    {
        auto cap = KmsPlaneCapture::create(*env->drm, env->path);
        ASSERT_TRUE(cap.ok()) << cap.error().message;
        auto c = cap.value().capture_current(now_us());
        ASSERT_TRUE(c.ok()) << c.error().message;

        auto d = env->out->disable();
        ASSERT_TRUE(d.ok()) << d.error().message;

        auto after = cap.value().capture_current(now_us());
        EXPECT_FALSE(after.ok()) << "capture_current succeeded on a disabled output";
        if (!after.ok())
            std::printf("capture after disable: errno %d: %s\n", after.error().code,
                        after.error().message.c_str());
    }
    EXPECT_LE(std::abs(hw::count_fds() - fds_start), 2);
}

TEST_F(HwCapture, FbSizeEqualsModeWithTearFree) {
    const Mode m = bring_up();
    ASSERT_GT(m.width, 0);
    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    ASSERT_TRUE(cap.ok()) << cap.error().message;
    auto c = cap.value().capture_current(now_us());
    ASSERT_TRUE(c.ok()) << c.error().message;
    const CapturedFrame &f = c.value();
    EXPECT_EQ(f.width, m.width);
    EXPECT_EQ(f.height, m.height);
    EXPECT_EQ(f.num_planes, 1u);
    EXPECT_EQ(f.src.x, 0u);
    EXPECT_EQ(f.src.y, 0u);
    EXPECT_EQ(f.src.w, m.width);
    EXPECT_EQ(f.src.h, m.height);
    std::printf("fourcc=0x%08x modifier=0x%016llx (expected XR24 0x34325258, 0x0200000010401b04)\n",
                f.fourcc, static_cast<unsigned long long>(f.modifier));
}

TEST_F(HwCapture, TearFreeToggleInvalidatesCache) {
    const Mode m = bring_up();
    ASSERT_GT(m.width, 0);
    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    ASSERT_TRUE(cap.ok()) << cap.error().message;
    ASSERT_TRUE(cap.value().capture_current(now_us()).ok());

    struct Restore {
        VirtualOutput *out;
        ~Restore() { (void)out->set_tearfree(true); }
    } restore{env->out.get()};

    ASSERT_TRUE(env->out->set_tearfree(false).ok());
    cap.value().invalidate();
    std::this_thread::sleep_for(500ms);
    (void)cap.value().capture_current(now_us()); // result depends on layout; just must not crash

    ASSERT_TRUE(env->out->set_tearfree(true).ok());
    cap.value().invalidate();
    std::this_thread::sleep_for(1500ms);
    auto again = cap.value().capture_current(now_us());
    ASSERT_TRUE(again.ok()) << again.error().message;
    EXPECT_EQ(again.value().width, m.width);
    EXPECT_EQ(again.value().height, m.height);
}

TEST_F(HwCapture, RejectsMultiPlaneFbWhenTearFreeOff) {
    const Mode m = bring_up();
    ASSERT_GT(m.width, 0);
    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    ASSERT_TRUE(cap.ok()) << cap.error().message;

    // Always restore TearFree on, even when an assertion below fails.
    struct Restore {
        VirtualOutput *out;
        ~Restore() { (void)out->set_tearfree(true); }
    } restore{env->out.get()};

    ASSERT_TRUE(env->out->set_tearfree(false).ok());
    cap.value().invalidate();
    std::this_thread::sleep_for(1500ms);
    auto off = cap.value().capture_current(now_us());
    ASSERT_FALSE(off.ok()) << "multi-plane/DCC FB was accepted with TearFree off";
    EXPECT_EQ(off.error().code, ENOTSUP) << off.error().message;
    std::printf("TearFree off -> %s\n", off.error().message.c_str());

    ASSERT_TRUE(env->out->set_tearfree(true).ok());
    cap.value().invalidate();
    std::this_thread::sleep_for(1500ms);
    auto on = cap.value().capture_current(now_us());
    ASSERT_TRUE(on.ok()) << on.error().message;
    EXPECT_EQ(on.value().width, m.width);
    EXPECT_EQ(on.value().height, m.height);
}

TEST_F(HwCapture, NoFdLeak1000Captures) {
    const Mode m = bring_up();
    ASSERT_GT(m.width, 0);
    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    ASSERT_TRUE(cap.ok()) << cap.error().message;
    KmsPlaneCapture &kc = cap.value();
    for (int i = 0; i < 5; ++i)
        ASSERT_TRUE(kc.capture_current(now_us()).ok());
    kc.invalidate();
    ASSERT_TRUE(kc.capture_current(now_us()).ok());
    const int base = hw::count_fds();
    const uint32_t gem0 = kc.last_gem_handle();
    uint32_t gem_max = gem0;
    for (int i = 0; i < 1000; ++i) {
        kc.invalidate();
        auto c = kc.capture_current(now_us());
        ASSERT_TRUE(c.ok()) << "iteration " << i << ": " << c.error().message;
        gem_max = std::max(gem_max, kc.last_gem_handle());
    }
    const int end = hw::count_fds();
    std::printf("fds base=%d end=%d gem first=%u max=%u\n", base, end, gem0, gem_max);
    EXPECT_LE(std::abs(end - base), 2);
    EXPECT_LE(gem_max, gem0 + 4) << "GEM handle numbers keep growing: handle leak";
}

} // namespace
} // namespace maya
