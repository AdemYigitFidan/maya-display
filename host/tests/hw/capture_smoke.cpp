// capture_smoke: end-to-end check of output + KMS capture + FrameLoop on real
// hardware. Prints measurements and a final "SMOKE PASS|FAIL" line.
//   maya_capture_smoke [--idle-seconds 10] [--scroll-seconds 10]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "clock.hpp"
#include "frame_loop.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"

#ifndef MAYA_GEN_ACTIVITY_PATH
#error "MAYA_GEN_ACTIVITY_PATH must be defined by CMake"
#endif

namespace maya {
namespace {

using namespace std::chrono_literals;

volatile std::sig_atomic_t g_stop = 0;
extern "C" void on_signal(int) { g_stop = 1; }

// Interruptible sleep: returns early once SIGINT/SIGTERM was received so the
// destructors (OutputGuard, Activity) still run.
void nap(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    while (!g_stop && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(50ms, d));
}

struct Verdict {
    bool ok = true;
    void fail(const std::string &why) {
        std::printf("FAIL: %s\n", why.c_str());
        ok = false;
    }
};

// Starts gen_activity.sh scroll; always stops it on destruction.
class Activity {
  public:
    // Kills any xterm left by an earlier (killed) run; harmless when none exists.
    static void stop_stale() {
        const std::string cmd =
            std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' stop >/dev/null 2>&1";
        (void)!std::system(cmd.c_str());
    }
    bool start() {
        const std::string cmd = std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' scroll";
        started_ = std::system(cmd.c_str()) == 0;
        return started_;
    }
    void stop() {
        if (!started_)
            return;
        const std::string cmd = std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' stop";
        if (std::system(cmd.c_str()) != 0)
            std::fprintf(stderr, "warning: gen_activity.sh stop failed\n");
        started_ = false;
    }
    ~Activity() { stop(); }

  private:
    bool started_ = false;
};

LoopStats delta(const LoopStats &a, const LoopStats &b) {
    return LoopStats{b.wakeups_total - a.wakeups_total,
                     b.wakeups_idle - a.wakeups_idle,
                     b.vblanks - a.vblanks,
                     b.fb_changes - a.fb_changes,
                     b.fb_unique, // cumulative since loop start: absolute, not a delta
                     b.frames_captured - a.frames_captured,
                     b.damage_events - a.damage_events,
                     b.capture_errors - a.capture_errors};
}

int run(int idle_s, int scroll_s) {
    Verdict v;
    auto er = hw::open_all();
    if (!er.ok()) {
        std::printf("SMOKE FAIL: %s\n", er.error().message.c_str());
        return 1;
    }
    Activity::stop_stale();
    auto env = std::move(er).value(); // guard in Env switches the output off on every exit path

    if (auto e = env->out->enable(); !e.ok()) {
        std::printf("SMOKE FAIL: enable: %s\n", e.error().message.c_str());
        return 1;
    }
    if (auto t = env->out->set_tearfree(true); !t.ok()) {
        std::printf("SMOKE FAIL: set_tearfree: %s\n", t.error().message.c_str());
        return 1;
    }
    nap(1500ms);
    if (auto rp = env->resolve_path(); !rp.ok()) { // needs an active crtc: after enable()
        std::printf("SMOKE FAIL: resolve KMS path: %s\n", rp.error().message.c_str());
        return 1;
    }
    auto mode = env->out->current_mode();
    if (!mode.ok()) {
        std::printf("SMOKE FAIL: current_mode: %s\n", mode.error().message.c_str());
        return 1;
    }
    const uint32_t mw = mode.value().width, mh = mode.value().height;
    std::printf("mode %ux%u@%.2f\n", mw, mh, mode.value().refresh_hz);

    // Desktop-space rect of the output, so unrelated damage (eDP) is ignored.
    Rect rect{};
    {
        auto randr = make_xcb_randr(env->req.c);
        auto outs = randr->list_outputs();
        if (outs.ok())
            for (const auto &o : outs.value())
                if (o.name == env->out->randr_name() && o.connected && o.crtc_active)
                    rect = Rect{static_cast<uint32_t>(o.x < 0 ? 0 : o.x),
                                static_cast<uint32_t>(o.y < 0 ? 0 : o.y), mw, mh};
    }
    if (rect.w == 0) {
        std::printf("SMOKE FAIL: output %s not found active in RandR (rect lookup failed)\n",
                    env->out->randr_name().c_str());
        return 1;
    }
    std::printf("output rect %u,%u %ux%u\n", rect.x, rect.y, rect.w, rect.h);

    auto cap = KmsPlaneCapture::create(*env->drm, env->path);
    if (!cap.ok()) {
        std::printf("SMOKE FAIL: capture create: %s\n", cap.error().message.c_str());
        return 1;
    }

    std::atomic<uint64_t> bad_size{0}, idle_since_us{now_us()}, bad_planes{0}, fourcc{0},
        modifier{0};
    FrameLoopCallbacks cbs;
    cbs.on_frame = [&](const CapturedFrame &f, FrameKind, bool) {
        if (f.width != mw || f.height != mh)
            bad_size.fetch_add(1);
        if (f.num_planes != 1)
            bad_planes.fetch_add(1);
        fourcc.store(f.fourcc);
        modifier.store(f.modifier);
    };
    cbs.on_state_change = [&](PacerState s) {
        if (s == PacerState::Idle)
            idle_since_us.store(now_us());
    };
    FrameLoopOptions opts;
    opts.output_rect = rect;
    auto lr = FrameLoop::create(*env->drm, cap.value(), env->ev.c, env->path, opts, cbs);
    if (!lr.ok()) {
        std::printf("SMOKE FAIL: FrameLoop::create: %s\n", lr.error().message.c_str());
        return 1;
    }
    auto loop = std::move(lr).value();
    if (auto s = loop->start(); !s.ok()) {
        std::printf("SMOKE FAIL: start: %s\n", s.error().message.c_str());
        return 1;
    }

    // --- Idle window ---
    const uint64_t wait_start = now_us();
    bool settled = false;
    while (!g_stop && now_us() - wait_start < 30'000'000ull) {
        if (loop->state() == PacerState::Idle && now_us() - idle_since_us.load() >= 1'000'000ull) {
            settled = true;
            break;
        }
        nap(50ms);
    }
    if (g_stop)
        v.fail("interrupted by signal");
    else if (!settled)
        v.fail("desktop never settles (pacer not Idle for >=1 s within 30 s)");
    else {
        const LoopStats a = loop->stats();
        nap(std::chrono::seconds(idle_s));
        const LoopStats d = delta(a, loop->stats());
        std::printf(
            "IDLE %ds: wakeups_idle=%llu wakeups_total=%llu damage_events=%llu vblanks=%llu\n",
            idle_s, (unsigned long long)d.wakeups_idle, (unsigned long long)d.wakeups_total,
            (unsigned long long)d.damage_events, (unsigned long long)d.vblanks);
        if (d.wakeups_idle != 0)
            v.fail("idle wakeups_idle != 0");
    }

    // --- Scroll window ---
    {
        Activity act;
        if (!act.start()) {
            v.fail("gen_activity.sh scroll failed (no DISPLAY, xterm missing or a stale activity "
                   "is still running; see stderr above)");
        } else {
            nap(1500ms); // let xterm map and start scrolling
            const LoopStats a = loop->stats();
            const uint64_t t0 = now_us();
            nap(std::chrono::seconds(scroll_s));
            const LoopStats d = delta(a, loop->stats());
            const double secs = static_cast<double>(now_us() - t0) / 1e6;
            const double fps = static_cast<double>(d.fb_changes) / secs;
            std::printf("SCROLL %ds: fb_changes/s=%.2f fb_unique=%llu frames_captured=%llu "
                        "capture_errors=%llu vblanks=%llu damage_events=%llu\n",
                        static_cast<int>(secs + 0.5), fps, (unsigned long long)d.fb_unique,
                        (unsigned long long)d.frames_captured, (unsigned long long)d.capture_errors,
                        (unsigned long long)d.vblanks, (unsigned long long)d.damage_events);
            std::printf("format fourcc=0x%08llx modifier=0x%016llx\n",
                        (unsigned long long)fourcc.load(), (unsigned long long)modifier.load());
            if (fps < 58.0 || fps > 60.5)
                v.fail("fb_changes/s outside 58.0-60.5");
            if (d.capture_errors != 0)
                v.fail("capture_errors != 0");
            if (d.fb_unique < 2 || d.fb_unique > 4)
                v.fail("fb_unique outside 2-4 after the scroll window");
            if (d.frames_captured == 0)
                v.fail("no frames captured during the scroll window");
            if (g_stop)
                v.fail("interrupted by signal");
        }
        act.stop();
    }

    // --- Back to Idle ---
    nap(1s);
    bool back = false;
    for (int i = 0; i < 60 && !back && !g_stop; ++i) {
        back = loop->state() == PacerState::Idle;
        if (!back)
            nap(50ms);
    }
    if (!back)
        v.fail("pacer did not return to Idle after activity stopped");

    if (auto s = loop->stop(); !s.ok())
        v.fail("loop exited with error: " + s.error().message);
    if (loop->stats().capture_errors != 0)
        v.fail("capture_errors != 0 over the whole run: " +
               std::to_string(loop->stats().capture_errors));
    if (bad_planes.load() != 0)
        v.fail("frames with num_planes != 1: " + std::to_string(bad_planes.load()));
    if (bad_size.load() != 0)
        v.fail("frames with size != current mode: " + std::to_string(bad_size.load()));
    return v.ok ? 0 : 1;
}

} // namespace
} // namespace maya

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // keep numbers even if the process dies abruptly
    struct sigaction sa {};
    sa.sa_handler = maya::on_signal; // no SA_RESTART: nap() polls g_stop
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    int idle_s = 10, scroll_s = 10;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--idle-seconds") && i + 1 < argc)
            idle_s = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--scroll-seconds") && i + 1 < argc)
            scroll_s = std::atoi(argv[++i]);
        else {
            std::fprintf(stderr, "usage: %s [--idle-seconds N] [--scroll-seconds N]\n", argv[0]);
            return 2;
        }
    }
    if (idle_s < 1 || scroll_s < 1)
        return 2;
    const int rc = maya::run(idle_s, scroll_s);
    std::printf("SMOKE %s\n", rc == 0 ? "PASS" : "FAIL");
    std::fflush(stdout);
    return rc;
}
