// Hardware tests for the daemon's StreamPipeline lifecycle (HwStream.*) and the in-process
// Session with a fake tablet (HwSession.*) (label "hw"). They need the virtual output,
// drm.edid_firmware and CAP_SYS_ADMIN like the S06/S07 hw tests.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "fake_tablet.hpp"
#include "gpu_clock_boost.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"
#include "session.hpp"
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

// ---------------------------------------------------------------------------------- HwSession

// In-process Session (no_adb, ephemeral ports) driven by a FakeTablet.
class HwSession : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
        hw::Activity::stop_stale();
        stats_dir = std::filesystem::temp_directory_path() / "maya_session_hw_stats";
        std::filesystem::create_directories(stats_dir);
    }
    void TearDown() override {
        stop_session();
        activity.stop();
        std::filesystem::remove_all(stats_dir);
    }

    void start_session() {
        SessionOptions so;
        so.cfg.connector = hw::connector_name();
        so.cfg.video_port = 0;
        so.cfg.control_port = 0;
        so.cfg.stats_dir = stats_dir.string();
        so.no_adb = true;
        auto s = Session::create(std::move(so));
        ASSERT_TRUE(s.ok()) << s.error().message;
        session = std::move(s).value();
        thread = std::thread([this] { run_rc = session->run(stop); });
    }
    // Scroll activity only once the session has enabled the virtual output (see
    // Env::wait_output_enabled). Fails if the output never appears.
    bool start_activity_when_enabled() {
        activity.stop();
        if (!env->wait_output_enabled(5000)) {
            ADD_FAILURE() << "virtual output never became active";
            return false;
        }
        return activity.start("scroll");
    }
    void stop_session() {
        if (!thread.joinable())
            return;
        stop.store(true);
        session->wake();
        thread.join();
    }
    std::unique_ptr<hw::FakeTablet> tablet() {
        auto t =
            hw::FakeTablet::connect(session->port(Channel::Video), session->port(Channel::Control));
        EXPECT_TRUE(t.ok()) << (t.ok() ? "" : t.error().message);
        return t.ok() ? std::move(t).value() : nullptr;
    }
    bool wait_output(bool on, std::chrono::milliseconds d) {
        const auto end = std::chrono::steady_clock::now() + d;
        while (std::chrono::steady_clock::now() < end) {
            if (env->out->connected() == on)
                return true;
            std::this_thread::sleep_for(50ms);
        }
        return env->out->connected() == on;
    }
    // HELLO -> CONFIG; returns the CONFIG (checks that it arrived).
    std::optional<MayaConfig> handshake(hw::FakeTablet &t) {
        EXPECT_TRUE(t.send_hello(hw::FakeTablet::make_hello()));
        auto m = t.wait_control(MAYA_MSG_CONFIG, 20000);
        MayaConfig c{};
        if (!m || !m->as(c)) {
            ADD_FAILURE() << "no CONFIG";
            return std::nullopt;
        }
        return c;
    }

    std::unique_ptr<hw::Env> env;
    std::filesystem::path stats_dir;
    hw::Activity activity;
    std::unique_ptr<Session> session;
    std::atomic<bool> stop{false};
    std::thread thread;
    int run_rc = -1;
};

TEST_F(HwSession, HandshakeConfigIdrStream) {
    start_session();
    ASSERT_NE(session, nullptr);
    auto t = tablet();
    ASSERT_NE(t, nullptr);
    auto cfg = handshake(*t);
    ASSERT_TRUE(cfg.has_value());
    ASSERT_TRUE(start_activity_when_enabled());
    EXPECT_EQ(cfg->codec_fourcc, MAYA_FOURCC_HEVC);
    EXPECT_EQ(cfg->enc_w, 2944);
    EXPECT_EQ(cfg->enc_h, 1840);
    EXPECT_EQ(cfg->link_class, 0);
    EXPECT_EQ(cfg->color_standard, 1);
    EXPECT_EQ(cfg->color_range, 1);

    auto au = t->next_video(10000);
    ASSERT_TRUE(au.has_value());
    EXPECT_EQ(au->type, MAYA_MSG_VIDEO_AU);
    EXPECT_EQ(au->seq, 0u);
    EXPECT_EQ(au->flags & (MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG),
              MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG);
    for (uint32_t i = 1; i < 100; ++i) {
        au = t->next_video(5000);
        ASSERT_TRUE(au.has_value()) << "frame " << i;
        ASSERT_EQ(au->type, MAYA_MSG_VIDEO_AU);
        ASSERT_EQ(au->seq, i);
    }
}

TEST_F(HwSession, BadVersionGetsByeVersion) {
    start_session();
    ASSERT_NE(session, nullptr);
    auto t = tablet();
    ASSERT_NE(t, nullptr);
    ASSERT_TRUE(t->send_hello(hw::FakeTablet::make_hello(2)));
    auto m = t->wait_control(MAYA_MSG_BYE, 5000);
    ASSERT_TRUE(m.has_value());
    MayaBye b{};
    ASSERT_TRUE(m->as(b));
    EXPECT_EQ(b.reason, MAYA_BYE_REASON_VERSION);
    EXPECT_FALSE(env->out->connected()) << "the output must never have been enabled";
    EXPECT_TRUE(t->wait_control_closed(3000));
    EXPECT_FALSE(env->out->connected());
}

TEST_F(HwSession, NoHelloTimesOutAndRecovers) {
    start_session();
    ASSERT_NE(session, nullptr);
    {
        auto t = tablet();
        ASSERT_NE(t, nullptr);
        // No HELLO: the daemon closes the connection after ~5 s.
        EXPECT_TRUE(t->wait_control_closed(9000));
    }
    auto t2 = tablet();
    ASSERT_NE(t2, nullptr);
    auto cfg = handshake(*t2);
    EXPECT_TRUE(cfg.has_value());
}

TEST_F(HwSession, ClientDropReturnsToWait) {
    start_session();
    ASSERT_NE(session, nullptr);
    int baseline = -1;
    for (int cycle = 0; cycle < 2; ++cycle) {
        SCOPED_TRACE("cycle " + std::to_string(cycle));
        {
            auto t = tablet();
            ASSERT_NE(t, nullptr);
            ASSERT_TRUE(handshake(*t).has_value());
            ASSERT_TRUE(start_activity_when_enabled()); // restarted every cycle: the output went
                                                        // away in between
            auto au = t->next_video(10000);
            ASSERT_TRUE(au.has_value());
            EXPECT_EQ(au->seq, 0u); // seq restarts per connection
            EXPECT_TRUE(au->flags & MAYA_FLAG_KEYFRAME);
            EXPECT_TRUE(wait_output(true, 2000ms));
            activity.stop();
            t->close(); // both sockets
        }
        EXPECT_TRUE(wait_output(false, 2000ms)) << "output must be OFF within 2 s of the drop";
        std::this_thread::sleep_for(300ms); // let the session thread finish its teardown
        const int fds = hw::count_fds();
        if (cycle == 0)
            baseline = fds;
        else
            EXPECT_EQ(fds, baseline);
    }
}

TEST_F(HwSession, RequestIdrProducesKeyframe) {
    start_session();
    ASSERT_NE(session, nullptr);
    auto t = tablet();
    ASSERT_NE(t, nullptr);
    ASSERT_TRUE(handshake(*t).has_value());
    ASSERT_TRUE(start_activity_when_enabled());
    for (int i = 0; i < 30; ++i)
        ASSERT_TRUE(t->next_video(5000).has_value());
    ASSERT_TRUE(t->send_request_idr(MAYA_IDR_REASON_CONFIG_CHANGE));
    // Frames already in flight may arrive first; a KEYFRAME must follow within 200 ms.
    const auto end = std::chrono::steady_clock::now() + 200ms;
    bool key = false;
    while (!key && std::chrono::steady_clock::now() < end) {
        auto au = t->next_video(200);
        if (au && (au->flags & MAYA_FLAG_KEYFRAME))
            key = true;
    }
    EXPECT_TRUE(key);
}

TEST_F(HwSession, StopSignalSendsBye) {
    start_session();
    ASSERT_NE(session, nullptr);
    auto t = tablet();
    ASSERT_NE(t, nullptr);
    ASSERT_TRUE(handshake(*t).has_value());
    ASSERT_TRUE(start_activity_when_enabled());
    ASSERT_TRUE(t->next_video(10000).has_value());
    stop.store(true);
    session->wake();
    auto m = t->wait_control(MAYA_MSG_BYE, 5000);
    ASSERT_TRUE(m.has_value());
    MayaBye b{};
    ASSERT_TRUE(m->as(b));
    EXPECT_EQ(b.reason, MAYA_BYE_REASON_NORMAL);
    thread.join();
    EXPECT_EQ(run_rc, 0);
    EXPECT_FALSE(env->out->connected());
}

} // namespace
} // namespace maya
