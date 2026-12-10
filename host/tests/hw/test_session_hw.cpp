// Hardware tests for the daemon's StreamPipeline lifecycle (label "hw"). They need the virtual
// output, drm.edid_firmware and CAP_SYS_ADMIN like the S06/S07 hw tests. No sender, no clients.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "gpu_clock_boost.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"
#include "stream_pipeline.hpp"
#include "va_context.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

class HwStream : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
        auto v = VaContext::open(env->drm->render_node_path());
        ASSERT_TRUE(v.ok()) << v.error().message;
        va = std::make_unique<VaContext>(std::move(v).value());
        // Off: the tests must not touch the GPU power state.
        gov = std::make_unique<ClockBoostGovernor>(*env->drm, BoostPolicy::Off);
        cfg.connector = hw::connector_name();
    }

    // Switches the enabled output to w x h via RandR (no-op when already there).
    Result<void> switch_mode(uint32_t w, uint32_t h) {
        auto cur = env->out->current_mode();
        if (cur.ok() && cur.value().width == w && cur.value().height == h)
            return Ok();
        auto randr = make_xcb_randr(env->req.c);
        auto outs = randr->list_outputs();
        if (!outs.ok())
            return outs.error();
        for (const auto &o : outs.value()) {
            if (o.name != env->out->randr_name() || !o.connected)
                continue;
            for (const auto &m : o.modes) {
                if (m.width != w || m.height != h)
                    continue;
                if (auto r = randr->enable_output(o.name, m.id, o.x, o.y); !r.ok())
                    return r.error();
                if (auto t = env->out->set_tearfree(true); !t.ok())
                    return t.error();
                std::this_thread::sleep_for(1500ms);
                return Ok();
            }
        }
        return Err(ENOENT, "mode not offered");
    }

    StreamEnv stream_env() {
        return StreamEnv{*env->drm, *env->out, *va, *gov, env->req.c, env->ev.c, cfg};
    }

    // Declaration order = reverse destruction: governor and VA context before the env guard.
    std::unique_ptr<hw::Env> env;
    std::unique_ptr<VaContext> va;
    std::unique_ptr<ClockBoostGovernor> gov;
    Config cfg;
};

TEST_F(HwStream, BuildDestroyCyclesNoLeak) {
    // Baseline is taken after cycle 0 (one-time lazy fds settle); every later cycle must
    // return to it exactly.
    int baseline = -1;
    for (int cycle = 0; cycle < 4; ++cycle) {
        SCOPED_TRACE("cycle " + std::to_string(cycle));
        (void)env->out->disable();
        ASSERT_TRUE(env->out->enable().ok());
        ASSERT_TRUE(env->out->set_tearfree(true).ok());
        std::this_thread::sleep_for(1500ms);
        if (cycle == 1) {
            auto sw = switch_mode(1472, 920);
            ASSERT_TRUE(sw.ok()) << sw.error().message;
        }
        auto m = env->out->current_mode();
        ASSERT_TRUE(m.ok()) << m.error().message;
        if (cycle == 1) {
            EXPECT_EQ(m.value().width, 1472);
            EXPECT_EQ(m.value().height, 920);
        }
        {
            StreamEnv se = stream_env();
            auto sp = StreamPipeline::build(se, m.value(), LinkClass::Usb2, StreamHooks{});
            ASSERT_TRUE(sp.ok()) << sp.error().message;
            auto st = sp.value()->start();
            ASSERT_TRUE(st.ok()) << st.error().message;
            std::this_thread::sleep_for(300ms);
            sp.value()->stop();
        }
        ASSERT_TRUE(env->out->disable().ok());
        EXPECT_FALSE(env->out->connected());
        const int fds = hw::count_fds();
        if (cycle == 0)
            baseline = fds;
        else
            EXPECT_EQ(fds, baseline);
    }
}

TEST_F(HwStream, TearFreeOnAfterEnable) {
    ASSERT_TRUE(env->out->enable().ok());
    // Session responsibility, done here by hand before any StreamPipeline exists.
    ASSERT_TRUE(env->out->set_tearfree(true).ok());
    std::this_thread::sleep_for(1500ms);

    // xrandr --prop: the "TearFree: on" line sits in the indented block of our output.
    std::string text;
    if (FILE *p = ::popen("xrandr --prop 2>/dev/null", "r")) {
        char buf[512];
        while (std::fgets(buf, sizeof buf, p))
            text += buf;
        ::pclose(p);
    }
    const std::string name = env->out->randr_name();
    // Anchored at the line start: "DP-1 " must not match inside "eDP-1 ".
    size_t at = std::string::npos;
    for (const char *state : {" connected", " disconnected"}) {
        const std::string head = name + state;
        if (text.compare(0, head.size(), head) == 0)
            at = 0;
        else if (size_t p = text.find("\n" + head); p != std::string::npos)
            at = p + 1;
        if (at != std::string::npos)
            break;
    }
    ASSERT_NE(at, std::string::npos) << "output " << name << " not in xrandr --prop";
    size_t end = text.find('\n', at);
    while (end != std::string::npos && end + 1 < text.size() &&
           (text[end + 1] == ' ' || text[end + 1] == '\t'))
        end = text.find('\n', end + 1); // indented lines belong to this output's block
    if (end == std::string::npos)
        end = text.size();
    const std::string block = text.substr(at, end - at);
    EXPECT_NE(block.find("TearFree: on"), std::string::npos) << block;

    // Single scanout plane: the first capture must not report ENOTSUP.
    auto rp = env->resolve_path();
    ASSERT_TRUE(rp.ok()) << rp.error().message;
    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    ASSERT_TRUE(cap.ok()) << cap.error().message;
    hw::Activity::stop_stale();
    hw::Activity activity;
    ASSERT_TRUE(activity.start("scroll"));
    std::this_thread::sleep_for(500ms);
    auto c = cap.value().capture_current(now_us());
    EXPECT_TRUE(c.ok()) << (c.ok() ? "" : c.error().message);
    activity.stop();
}

} // namespace
} // namespace maya
