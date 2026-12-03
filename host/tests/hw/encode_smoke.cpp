// encode_smoke: end-to-end check of the S07 encode path on real hardware.
//   virtual output -> FrameLoop -> EncodePipeline (VaDmabufConverter + HevcEncoder +
//   RateController) with ClockBoostGovernor; one stream + CSV sidecar per mode, then a "levels"
//   stream for the full-range check. Prints measurements and a final "SMOKE PASS|FAIL" line.
//
//   maya_encode_smoke [--modes 2944x1840:10,1472x920:10,2208x1380:4,1960x1224:4]
//                     [--boost auto|pstate|peak|sysfs|none] [--no-boost] [--link usb2|usb3]
//                     [--idr-at-s 5] [--levels-s 3] [--out-dir /tmp]
//
// CSV columns (first line "# p_cap=<B> idr_cap=<B> refine_cap=<B> mode=<WxH> coded=<WxH>
// crop_r=<n> crop_b=<n>", then the header):
//   idx,kind,idr,qp,bytes,import_us,vpp_us,encode_us,total_us   (kind = Normal|Refinement,
//   idr = 0|1, bytes = encoded frame size, *_us = stage times). The levels segment skips the
//   Normal-P count and p95 gates (static content); it only needs frames, an IDR and no errors.
// Files: <out-dir>/encode_smoke_<WxH>.hevc/.csv and encode_smoke_levels.hevc/.csv. Validate with
// host/scripts/verify_stream.sh. ffmpeg is not linked: the streams are written as raw Annex B.
#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "encode_pipeline.hpp"
#include "frame_loop.hpp"
#include "gpu_clock_boost.hpp"
#include "hevc_encoder.hpp"
#include "hevc_headers.hpp"
#include "hw_common.hpp"
#include "kms_plane_capture.hpp"
#include "rate_controller.hpp"
#include "va_context.hpp"
#include "va_dmabuf_converter.hpp"

#ifndef MAYA_GEN_ACTIVITY_PATH
#error "MAYA_GEN_ACTIVITY_PATH must be defined by CMake"
#endif

namespace maya {
namespace {

using namespace std::chrono_literals;

volatile std::sig_atomic_t g_stop = 0;
extern "C" void on_signal(int) { g_stop = 1; }

// Interruptible sleep: returns early on SIGINT/SIGTERM so the destructors (OutputGuard,
// Activity, ClockBoost) still run.
void nap(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    while (!g_stop && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(50ms, d));
}

double cpu_seconds() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

#if defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif
#else
constexpr bool kSanitized = false;
#endif
#ifdef NDEBUG
constexpr const char *kBuildType = "release";
#else
constexpr const char *kBuildType = "debug";
#endif

struct Verdict {
    bool ok = true;
    void fail(const std::string &why) {
        std::printf("FAIL: %s\n", why.c_str());
        ok = false;
    }
};

// Starts gen_activity.sh <verb>; always stops it on destruction.
class Activity {
  public:
    static void stop_stale() {
        const std::string cmd =
            std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' stop >/dev/null 2>&1";
        (void)!std::system(cmd.c_str());
    }
    bool start(const char *verb) {
        const std::string cmd = std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' " + verb;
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

struct ModeSpec {
    uint32_t w = 0, h = 0;
    int seconds = 0;
};

struct Options {
    std::vector<ModeSpec> modes{
        {2944, 1840, 10}, {1472, 920, 10}, {2208, 1380, 4}, {1960, 1224, 4}};
    BoostPolicy boost = BoostPolicy::Auto;
    PstateLevel level = PstateLevel::MinSclk; // `--boost peak` selects PEAK (measurement only)
    LinkClass link = LinkClass::Usb2;
    int idr_at_s = 5;
    int levels_s = 3;
    std::string out_dir = "/tmp";
};

std::optional<std::vector<ModeSpec>> parse_modes(const std::string &s) {
    std::vector<ModeSpec> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t comma = std::min(s.find(',', pos), s.size());
        const std::string item = s.substr(pos, comma - pos);
        unsigned w = 0, h = 0;
        int secs = 0;
        char tail = 0;
        if (std::sscanf(item.c_str(), "%ux%u:%d%c", &w, &h, &secs, &tail) != 3 || w == 0 ||
            h == 0 || secs < 1)
            return std::nullopt;
        out.push_back({w, h, secs});
        pos = comma + 1;
    }
    return out;
}

// One CSV/stream row. Fixed-size and preallocated: the capture thread never allocates.
struct Row {
    uint8_t kind = 0; // 0 Normal, 1 Refinement
    uint8_t idr = 0;
    uint8_t qp = 0;
    uint32_t bytes = 0;
    uint32_t import_us = 0, vpp_us = 0, encode_us = 0, total_us = 0;
};

uint32_t percentile(std::vector<uint32_t> &v, double p) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    const auto idx =
        static_cast<size_t>(std::max(0.0, std::ceil(p * static_cast<double>(v.size())) - 1.0));
    return v[std::min(idx, v.size() - 1)];
}

struct Env2 {
    hw::Env &env;
    VaContext &va;
    ClockBoostGovernor &gov;
    const Options &opt;
};

// Switches the virtual output to w x h via RandR when it is not already there.
Result<void> ensure_mode(hw::Env &env, uint32_t w, uint32_t h) {
    auto cur = env.out->current_mode();
    if (cur.ok() && cur.value().width == w && cur.value().height == h)
        return Ok();
    auto randr = make_xcb_randr(env.req.c);
    auto outs = randr->list_outputs();
    if (!outs.ok())
        return outs.error();
    for (const auto &o : outs.value()) {
        if (o.name != env.out->randr_name() || !o.connected)
            continue;
        for (const auto &m : o.modes) {
            if (m.width != w || m.height != h)
                continue;
            if (auto r = randr->enable_output(o.name, m.id, o.x, o.y); !r.ok())
                return r.error();
            if (auto t = env.out->set_tearfree(true); !t.ok())
                std::fprintf(stderr, "warning: set_tearfree after mode switch: %s\n",
                             t.error().message.c_str());
            nap(1500ms);
            auto now = env.out->current_mode();
            if (!now.ok())
                return now.error();
            if (now.value().width != w || now.value().height != h)
                return Err(EIO, "mode switch did not take effect (current " +
                                    std::to_string(now.value().width) + "x" +
                                    std::to_string(now.value().height) + ")");
            return Ok();
        }
        return Err(ENOENT, "mode " + std::to_string(w) + "x" + std::to_string(h) +
                               " is not offered by the output");
    }
    return Err(ENOENT, "output not found connected in RandR");
}

Result<Rect> output_rect(hw::Env &env, uint32_t w, uint32_t h) {
    auto randr = make_xcb_randr(env.req.c);
    auto outs = randr->list_outputs();
    if (!outs.ok())
        return outs.error();
    for (const auto &o : outs.value())
        if (o.name == env.out->randr_name() && o.connected && o.crtc_active)
            return Rect{static_cast<uint32_t>(std::max<int32_t>(o.x, 0)),
                        static_cast<uint32_t>(std::max<int32_t>(o.y, 0)), w, h};
    return Err(ENOENT, "output " + env.out->randr_name() + " not found active in RandR");
}

struct SegmentResult {
    bool ok = false;
    double cpu_s = 0, wall_s = 0; // activity window only
};

// Everything for one stream. Members are destroyed in reverse order: loop (stops the capture
// thread) -> pipeline -> encoder -> converter -> capture.
struct Segment {
    std::unique_ptr<KmsPlaneCapture> capture;
    std::unique_ptr<VaDmabufConverter> conv;
    std::unique_ptr<IEncoder> enc;
    std::unique_ptr<EncodePipeline> pipeline;
    std::unique_ptr<FrameLoop> loop;
};

// verb: "scroll" or "levels". tag: file name part ("2944x1840" or "levels").
SegmentResult run_segment(Env2 &e, const ModeSpec &m, const char *verb, const std::string &tag,
                          int seconds, bool inject_idr) {
    SegmentResult res;
    Verdict v;
    const bool is_levels = std::strcmp(verb, "levels") == 0;
    hw::Env &env = e.env;
    std::printf("=== segment %s (%ux%u, %s, %d s) ===\n", tag.c_str(), m.w, m.h, verb, seconds);

    if (auto r = ensure_mode(env, m.w, m.h); !r.ok()) {
        std::printf("FAIL: mode switch to %ux%u: %s\n", m.w, m.h, r.error().message.c_str());
        return res;
    }
    if (auto rp = env.resolve_path(); !rp.ok()) { // after enable: needs an active crtc
        std::printf("FAIL: resolve KMS path: %s\n", rp.error().message.c_str());
        return res;
    }
    auto rect = output_rect(env, m.w, m.h);
    if (!rect.ok()) {
        std::printf("FAIL: %s\n", rect.error().message.c_str());
        return res;
    }

    const RcConfig rc = make_rc_config(m.w, m.h, e.opt.link);
    const EncoderConfig ec = make_encoder_config(m.w, m.h);
    const Size cs = coded_size(m.w, m.h);

    Segment s;
    auto cap = KmsPlaneCapture::create(*env.drm, env.path);
    if (!cap.ok()) {
        std::printf("FAIL: capture create: %s\n", cap.error().message.c_str());
        return res;
    }
    s.capture = std::make_unique<KmsPlaneCapture>(std::move(cap).value());
    s.capture->invalidate();
    auto cv = VaDmabufConverter::create(e.va, {m.w, m.h, cs.w, cs.h, true});
    if (!cv.ok()) {
        std::printf("FAIL: converter: %s\n", cv.error().message.c_str());
        return res;
    }
    s.conv = std::move(cv).value();
    s.enc = make_hevc_encoder(e.va);
    if (auto c = s.enc->configure(ec); !c.ok()) {
        std::printf("FAIL: encoder configure: %s\n", c.error().message.c_str());
        return res;
    }

    // Preallocated recording (idle wait <= 30 s + 2 s start-up + window; 200 fps headroom).
    const size_t capacity = static_cast<size_t>(200) * static_cast<size_t>(seconds + 40);
    std::vector<Row> rows(capacity);
    std::atomic<size_t> nrows{0};
    std::atomic<uint64_t> overflow{0}, write_errors{0}, frame_errors{0};

    const std::string base = e.opt.out_dir + "/encode_smoke_" + tag;
    std::FILE *stream = std::fopen((base + ".hevc").c_str(), "wb");
    if (!stream) {
        std::printf("FAIL: cannot open %s.hevc for writing\n", base.c_str());
        return res;
    }
    std::vector<char> iobuf(1 << 20);
    std::setvbuf(stream, iobuf.data(), _IOFBF, iobuf.size());

    s.pipeline = std::make_unique<EncodePipeline>(
        *s.conv, *s.enc, rc, m.w, m.h, [&](const EncodedFrame &ef, uint64_t) {
            const FrameRecord &r = s.pipeline->last_record();
            if (!ef.data.empty() &&
                std::fwrite(ef.data.data(), 1, ef.data.size(), stream) != ef.data.size())
                write_errors.fetch_add(1);
            const size_t n = nrows.load(std::memory_order_relaxed);
            if (n >= rows.size()) {
                overflow.fetch_add(1);
                return;
            }
            Row &row = rows[n];
            row.kind = r.kind == FrameKind::Refinement ? 1 : 0;
            row.idr = r.idr ? 1 : 0;
            row.qp = r.qp;
            row.bytes = r.bytes;
            row.import_us = r.t.import_us;
            row.vpp_us = r.t.vpp_us;
            row.encode_us = r.t.encode_us;
            row.total_us = r.t.total_us;
            nrows.store(n + 1, std::memory_order_release);
        });
    s.capture->cache().set_on_evict([&](uint32_t id) { s.pipeline->on_evict(id); });

    std::atomic<uint64_t> idle_since_us{now_us()};
    FrameLoopCallbacks cbs;
    cbs.on_frame = [&](const CapturedFrame &f, FrameKind kind, bool force_idr) {
        auto r = s.pipeline->on_frame(f, kind, force_idr);
        if (!r.ok() && frame_errors.fetch_add(1) < 5)
            std::fprintf(stderr, "encode error: %s\n", r.error().message.c_str());
    };
    cbs.on_state_change = [&](PacerState st) {
        if (st == PacerState::Idle)
            idle_since_us.store(now_us());
        e.gov.on_state_change(st);
    };
    FrameLoopOptions fo;
    fo.output_rect = rect.value();
    auto lr = FrameLoop::create(*env.drm, *s.capture, env.ev.c, env.path, fo, cbs);
    if (!lr.ok()) {
        std::printf("FAIL: FrameLoop::create: %s\n", lr.error().message.c_str());
        std::fclose(stream);
        return res;
    }
    s.loop = std::move(lr).value();
    if (auto st = s.loop->start(); !st.ok()) {
        std::printf("FAIL: loop start: %s\n", st.error().message.c_str());
        std::fclose(stream);
        return res;
    }

    // Static desktop first, so the activity window is the only source of frames.
    const uint64_t wait_start = now_us();
    bool settled = false;
    while (!g_stop && now_us() - wait_start < 30'000'000ull) {
        if (s.loop->state() == PacerState::Idle &&
            now_us() - idle_since_us.load() >= 1'000'000ull) {
            settled = true;
            break;
        }
        nap(50ms);
    }
    if (!settled)
        v.fail(g_stop ? "interrupted by signal"
                      : "desktop never settles (pacer not Idle for >=1 s within 30 s)");

    size_t window_start = 0;
    double cpu0 = 0, t0 = 0;
    bool window_done = false;
    if (settled) {
        Activity act;
        if (!act.start(verb)) {
            v.fail(std::string("gen_activity.sh ") + verb +
                   " failed (DISPLAY/xterm/stale activity)");
        } else {
            nap(1500ms); // let xterm map and start drawing
            window_start = nrows.load(std::memory_order_acquire);
            cpu0 = cpu_seconds();
            t0 = static_cast<double>(now_us()) / 1e6;
            if (inject_idr && e.opt.idr_at_s > 0 && e.opt.idr_at_s < seconds) {
                nap(std::chrono::seconds(e.opt.idr_at_s));
                s.loop->request_idr(); // mid-stream IDR (P-frame to IDR transition)
                nap(std::chrono::seconds(seconds - e.opt.idr_at_s));
            } else {
                nap(std::chrono::seconds(seconds));
            }
            res.cpu_s = cpu_seconds() - cpu0;
            res.wall_s = static_cast<double>(now_us()) / 1e6 - t0;
            window_done = true;
            if (g_stop)
                v.fail("interrupted by signal");
        }
        act.stop();
    }
    if (is_levels)
        window_start = 0; // keep the xterm-mapping frames in the statistics
    nap(300ms);           // let the last refinement land before stopping

    if (auto st = s.loop->stop(); !st.ok())
        v.fail("loop exited with error: " + st.error().message);
    const LoopStats ls = s.loop->stats();
    const PipelineStats ps = s.pipeline->stats(); // loop stopped: safe
    s.loop.reset();                               // capture thread gone before we touch state
    if (std::fclose(stream) != 0)
        v.fail("closing the stream file failed");

    const size_t n = nrows.load(std::memory_order_acquire);

    // CSV sidecar.
    {
        std::FILE *c = std::fopen((base + ".csv").c_str(), "w");
        if (!c) {
            v.fail("cannot open " + base + ".csv");
        } else {
            const uint32_t crop_r = (cs.w - m.w) / 2, crop_b = (cs.h - m.h) / 2;
            std::fprintf(c,
                         "# p_cap=%u idr_cap=%u refine_cap=%u mode=%ux%u coded=%ux%u crop_r=%u "
                         "crop_b=%u\n",
                         rc.p_cap_bytes, rc.idr_cap_bytes, rc.refine_cap_bytes, m.w, m.h, cs.w,
                         cs.h, crop_r, crop_b);
            std::fprintf(c, "idx,kind,idr,qp,bytes,import_us,vpp_us,encode_us,total_us\n");
            for (size_t i = 0; i < n; ++i) {
                const Row &r = rows[i];
                std::fprintf(c, "%zu,%s,%u,%u,%u,%u,%u,%u,%u\n", i,
                             r.kind ? "Refinement" : "Normal", r.idr, r.qp, r.bytes, r.import_us,
                             r.vpp_us, r.encode_us, r.total_us);
            }
            if (std::fclose(c) != 0)
                v.fail("closing the CSV failed");
        }
    }

    // Statistics over Normal P frames inside the activity window (IDR / Refinement excluded).
    std::vector<uint32_t> tot, imp, vpp, enc;
    uint32_t max_p = 0;
    for (size_t i = window_start; i < n; ++i) {
        const Row &r = rows[i];
        if (r.kind != 0 || r.idr != 0)
            continue;
        tot.push_back(r.total_us);
        imp.push_back(r.import_us);
        vpp.push_back(r.vpp_us);
        enc.push_back(r.encode_us);
        max_p = std::max(max_p, r.bytes);
    }
    const uint32_t tot_p50 = percentile(tot, 0.50), tot_p95 = percentile(tot, 0.95);
    const uint32_t tot_max = tot.empty() ? 0 : tot.back();
    std::printf("frames=%zu idr=%llu refine=%llu normalP(window)=%zu qp=%u..%u bytes=%llu "
                "maxP=%u p_cap=%u\n",
                n, (unsigned long long)ps.idr, (unsigned long long)ps.refinements, tot.size(),
                ps.qp_min_seen, ps.qp_max_seen, (unsigned long long)ps.bytes, max_p,
                rc.p_cap_bytes);
    std::printf("total_us p50/p95/max=%u/%u/%u import_us p50/p95=%u/%u vpp_us p50/p95=%u/%u "
                "encode_us p50/p95=%u/%u\n",
                tot_p50, tot_p95, tot_max, percentile(imp, 0.5), percentile(imp, 0.95),
                percentile(vpp, 0.5), percentile(vpp, 0.95), percentile(enc, 0.5),
                percentile(enc, 0.95));
    if (window_done && res.wall_s > 0)
        std::printf(
            "window %.1f s: cpu %.3f s (%.2f%%) boost_path=%s level=%s toggles_last_us=%llu "
            "boost_log_failures=%llu\n",
            res.wall_s, res.cpu_s, 100.0 * res.cpu_s / res.wall_s, to_string(e.gov.active_path()),
            to_string(e.gov.active_level()), (unsigned long long)e.gov.last_toggle_us(),
            (unsigned long long)e.gov.logged_failures());
    std::printf("capture_errors=%llu pipeline_errors=%llu over_cap p/idr/refine=%llu/%llu/%llu "
                "frame_errors=%llu\n",
                (unsigned long long)ls.capture_errors, (unsigned long long)ps.errors,
                (unsigned long long)ps.over_cap_p, (unsigned long long)ps.over_cap_idr,
                (unsigned long long)ps.over_cap_refine, (unsigned long long)frame_errors.load());

    // Pass criteria. The levels clip is two static xterms: few or no Normal P frames, so the
    // count and timing gates apply to scroll segments only.
    if (!is_levels) {
        if (tot.size() < 30)
            v.fail("fewer than 30 Normal P frames in the activity window (" +
                   std::to_string(tot.size()) + ")");
        if (kSanitized && (m.w == 2944 || m.w == 1472))
            std::printf("NOTE: sanitizers are on; p95 gates are not representative "
                        "(measure on relwithdebinfo)\n");
        if (m.w == 2944 && m.h == 1840 && tot_p95 > 8000)
            v.fail("native total p95 " + std::to_string(tot_p95) + " us > 8000");
        if (m.w == 1472 && m.h == 920 && tot_p95 > 3000)
            v.fail("1472x920 total p95 " + std::to_string(tot_p95) + " us > 3000");
    }
    if (ps.errors != 0)
        v.fail("pipeline errors: " + std::to_string(ps.errors));
    if (ps.over_cap_p != 0)
        v.fail("Normal P frames over p_cap: " + std::to_string(ps.over_cap_p));
    if (ls.capture_errors != 0)
        v.fail("capture_errors: " + std::to_string(ls.capture_errors));
    if (overflow.load() != 0)
        v.fail("recording overflow: " + std::to_string(overflow.load()));
    if (write_errors.load() != 0)
        v.fail("stream write errors: " + std::to_string(write_errors.load()));
    if (n == 0 || ps.idr == 0)
        v.fail("no frames / no IDR encoded");
    res.ok = v.ok;
    return res;
}

std::string read_first_line(const std::string &path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

int run(const Options &opt) {
    Verdict v;
    std::printf("BUILD: %s%s\n", kBuildType, kSanitized ? "+asan" : "");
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

    auto vr = VaContext::open(env->drm->render_node_path());
    if (!vr.ok()) {
        std::printf("SMOKE FAIL: VaContext: %s\n", vr.error().message.c_str());
        return 1;
    }
    auto va = std::make_unique<VaContext>(std::move(vr).value());
    if (auto c = check_encode_requirements(va->caps()); !c.ok()) {
        std::printf("SMOKE FAIL: encode requirements: %s\n", c.error().message.c_str());
        return 1;
    }
    std::printf("VA vendor: %s (VA-API %d.%d), link=%s\n", va->caps().vendor.c_str(),
                va->caps().va_major, va->caps().va_minor,
                opt.link == LinkClass::Usb2 ? "usb2" : "usb3");

    auto gov = std::make_unique<ClockBoostGovernor>(*env->drm, opt.boost, opt.level);
    Env2 e{*env, *va, *gov, opt};

    double cpu_total = 0, wall_total = 0;
    for (const ModeSpec &m : opt.modes) {
        if (g_stop)
            break;
        const SegmentResult r =
            run_segment(e, m, "scroll", std::to_string(m.w) + "x" + std::to_string(m.h), m.seconds,
                        &m == &opt.modes.front());
        if (!r.ok)
            v.fail("segment " + std::to_string(m.w) + "x" + std::to_string(m.h) + " failed");
        cpu_total += r.cpu_s;
        wall_total += r.wall_s;
    }

    // Full-range clip: static white/black windows at the last mode.
    if (!g_stop && opt.levels_s > 0) {
        const SegmentResult r =
            run_segment(e, opt.modes.back(), "levels", "levels", opt.levels_s, false);
        if (!r.ok)
            v.fail("levels segment failed");
    }
    if (g_stop)
        v.fail("interrupted by signal");

    const double cpu_pct = wall_total > 0 ? 100.0 * cpu_total / wall_total : 0.0;
    std::printf("CPU over all scroll windows: %.3f s / %.1f s = %.2f%% (cross-check: pidstat -p "
                "<pid> 1)\n",
                cpu_total, wall_total, cpu_pct);
    if (kSanitized)
        std::printf("NOTE: sanitizers are on; CPU%% is inflated (measure on relwithdebinfo)\n");
    if (cpu_pct >= 5.0)
        v.fail("CPU " + std::to_string(cpu_pct) + "% >= 5%");

    // Boost must be fully undone on the way out.
    const std::string level_path =
        env->drm->sysfs_card_path() + "/device/power_dpm_force_performance_level";
    gov.reset();
    const std::string level = read_first_line(level_path);
    if (level.empty())
        std::printf("note: %s unreadable, level check skipped\n", level_path.c_str());
    else {
        std::printf("power_dpm_force_performance_level after release: %s\n", level.c_str());
        if (level != "auto")
            v.fail("power_dpm_force_performance_level is '" + level + "', expected 'auto'");
    }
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

    maya::Options opt;
    auto usage = [&] {
        std::fprintf(
            stderr,
            "usage: %s [--modes WxH:S,...] [--boost auto|pstate|peak|sysfs|none] [--no-boost]\n"
            "          [--link usb2|usb3] [--idr-at-s N] [--levels-s N] [--out-dir DIR]\n",
            argv[0]);
        return 2;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool has = i + 1 < argc;
        if (a == "--modes" && has) {
            auto m = maya::parse_modes(argv[++i]);
            if (!m)
                return usage();
            opt.modes = std::move(*m);
        } else if (a == "--boost" && has) {
            const std::string b = argv[++i];
            if (b == "auto")
                opt.boost = maya::BoostPolicy::Auto;
            else if (b == "pstate")
                opt.boost = maya::BoostPolicy::StablePstateOnly;
            else if (b == "peak") {
                opt.boost = maya::BoostPolicy::StablePstateOnly;
                opt.level = maya::PstateLevel::Peak;
            } else if (b == "sysfs")
                opt.boost = maya::BoostPolicy::SysfsOnly;
            else if (b == "none")
                opt.boost = maya::BoostPolicy::Off;
            else
                return usage();
        } else if (a == "--no-boost") {
            opt.boost = maya::BoostPolicy::Off;
        } else if (a == "--link" && has) {
            const std::string l = argv[++i];
            if (l == "usb2")
                opt.link = maya::LinkClass::Usb2;
            else if (l == "usb3")
                opt.link = maya::LinkClass::Usb3;
            else
                return usage();
        } else if (a == "--idr-at-s" && has) {
            opt.idr_at_s = std::atoi(argv[++i]);
        } else if (a == "--levels-s" && has) {
            opt.levels_s = std::atoi(argv[++i]);
        } else if (a == "--out-dir" && has) {
            opt.out_dir = argv[++i];
        } else {
            return usage();
        }
    }
    const int rc = maya::run(opt);
    std::printf("SMOKE %s\n", rc == 0 ? "PASS" : "FAIL");
    std::fflush(stdout);
    return rc;
}
