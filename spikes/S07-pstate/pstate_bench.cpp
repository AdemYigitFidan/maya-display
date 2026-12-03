// S07 spike: stable pstate level vs HEVC encode time, CPU impact and power. Not product code.
#include <fcntl.h>
#include <libdrm/amdgpu.h>
#include <libdrm/amdgpu_drm.h>
#include <time.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <glob.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "hevc_encoder.hpp"
#include "va_context.hpp"

using namespace maya;
using Clk = std::chrono::steady_clock;

static std::string slurp(const std::string &p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static std::string find_amd_render() {
    glob_t g{};
    std::string r;
    if (glob("/sys/class/drm/renderD*", 0, nullptr, &g) == 0)
        for (size_t i = 0; i < g.gl_pathc; i++) {
            std::string d = g.gl_pathv[i];
            if (slurp(d + "/device/vendor").find("0x1002") != std::string::npos)
                r = "/dev/dri/" + d.substr(d.rfind('/') + 1);
        }
    globfree(&g);
    return r;
}
static std::string find_amd_dev(const std::string &render) {
    return "/sys/class/drm/" + render.substr(render.rfind('/') + 1) + "/device";
}
static double thr_cpu() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double proc_cpu() { timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }

struct Pct { double p50, p95, max; };
static Pct pct(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    if (v.empty()) return {0, 0, 0};
    auto at = [&](double q) { return v[std::min(v.size() - 1, size_t(q * (v.size() - 1) + 0.5))]; };
    return {at(0.5), at(0.95), v.back()};
}

static std::string current_level(const std::string &file) {
    std::istringstream ss(slurp(file));
    std::string l, out;
    while (std::getline(ss, l)) if (l.find('*') != std::string::npos) out += l.substr(0, l.find('*') + 1) + ";";
    return out;
}

struct LevelRes {
    std::string name; uint32_t id;
    double set_us, get_ok;
    Pct paced, sparse;
    double bench_ops, enc_cpu_per_s, power_paced, power_sparse;
    double sparse_cpu_per_s;
    std::string dpm;
    double paced_mbps;
};

int main(int argc, char **argv) {
    const int reps = argc > 1 ? atoi(argv[1]) : 2;
    const std::string render = find_amd_render();
    const std::string devdir = find_amd_dev(render);
    std::printf("render=%s dev=%s\n", render.c_str(), devdir.c_str());
    std::string hw;
    { glob_t g{}; if (glob((devdir + "/hwmon/hwmon*").c_str(), 0, nullptr, &g) == 0 && g.gl_pathc) hw = g.gl_pathv[0]; globfree(&g); }

    auto vc = VaContext::open(render);
    if (!vc.ok()) { std::fprintf(stderr, "va open: %s\n", vc.error().message.c_str()); return 1; }
    VaContext &va = vc.value();
    auto enc = make_hevc_encoder(va);
    EncoderConfig cfg = make_encoder_config(2944, 1840);
    if (auto r = enc->configure(cfg); !r.ok()) { std::fprintf(stderr, "configure: %s\n", r.error().message.c_str()); return 1; }

    // 3 NV12 surfaces filled with distinct noise-textured patterns.
    const uint32_t W = cfg.coded_width, H = cfg.coded_height;
    VASurfaceID surf[3];
    VASurfaceAttrib sa{};
    sa.type = VASurfaceAttribPixelFormat; sa.flags = VA_SURFACE_ATTRIB_SETTABLE;
    sa.value.type = VAGenericValueTypeInteger; sa.value.value.i = VA_FOURCC_NV12;
    if (vaCreateSurfaces(va.display(), VA_RT_FORMAT_YUV420, W, H, surf, 3, &sa, 1) != VA_STATUS_SUCCESS) { std::fprintf(stderr, "surf\n"); return 1; }
    VAImageFormat fmt{}; fmt.fourcc = VA_FOURCC_NV12; fmt.byte_order = VA_LSB_FIRST; fmt.bits_per_pixel = 12;
    for (int s = 0; s < 3; s++) {
        VAImage img;
        if (vaCreateImage(va.display(), &fmt, W, H, &img) != VA_STATUS_SUCCESS) { std::fprintf(stderr, "img\n"); return 1; }
        uint8_t *p; vaMapBuffer(va.display(), img.buf, (void **)&p);
        uint32_t seed = 12345u + 777u * s;
        for (uint32_t y = 0; y < H; y++) {
            uint8_t *row = p + img.offsets[0] + y * img.pitches[0];
            for (uint32_t x = 0; x < W; x++) {
                if ((x & 3) == 0) seed = seed * 1664525u + 1013904223u;
                row[x] = uint8_t((x * 255 / W + y / 8 * (s + 1)) + ((seed >> 24) & 31));
            }
        }
        for (uint32_t y = 0; y < H / 2; y++) {
            uint8_t *row = p + img.offsets[1] + y * img.pitches[1];
            for (uint32_t x = 0; x < W; x++) { if ((x & 7) == 0) seed = seed * 1664525u + 1013904223u; row[x] = uint8_t(96 + ((seed >> 24) & 63)); }
        }
        vaUnmapBuffer(va.display(), img.buf);
        vaPutImage(va.display(), surf[s], img.image_id, 0, 0, W, H, 0, 0, W, H);
        vaDestroyImage(va.display(), img.image_id);
    }
    vaSyncSurface(va.display(), surf[0]);

    struct Lv { const char *n; uint32_t id; } levels[] = {{"none", AMDGPU_CTX_STABLE_PSTATE_NONE}, {"standard", AMDGPU_CTX_STABLE_PSTATE_STANDARD},
        {"min_sclk", AMDGPU_CTX_STABLE_PSTATE_MIN_SCLK}, {"min_mclk", AMDGPU_CTX_STABLE_PSTATE_MIN_MCLK}, {"peak", AMDGPU_CTX_STABLE_PSTATE_PEAK}};

    std::printf("rep,level,set_us,get_val,paced_p50,paced_p95,paced_max,sparse_p50,sparse_p95,sparse_max,bench_Mops,enc_cpu_s_per_s,sparse_cpu_s_per_s,power_paced_W,power_sparse_W,paced_MBps,dpm\n");
    for (int rep = 1; rep <= reps; rep++)
        for (auto &lv : levels) {
            int fd = open(render.c_str(), O_RDWR | O_CLOEXEC);
            amdgpu_device_handle dev; uint32_t ma, mi; amdgpu_context_handle ctx;
            if (fd < 0 || amdgpu_device_initialize(fd, &ma, &mi, &dev) || amdgpu_cs_ctx_create(dev, &ctx)) { std::fprintf(stderr, "amdgpu init\n"); return 1; }
            uint32_t out = 0;
            auto t0 = Clk::now();
            int r = amdgpu_cs_ctx_stable_pstate(ctx, AMDGPU_CTX_OP_SET_STABLE_PSTATE, lv.id, &out);
            double set_us = std::chrono::duration<double, std::micro>(Clk::now() - t0).count();
            uint32_t got = 99;
            int r2 = amdgpu_cs_ctx_stable_pstate(ctx, AMDGPU_CTX_OP_GET_STABLE_PSTATE, 0, &got);
            if (r || r2 || got != lv.id) std::fprintf(stderr, "WARN %s set=%d get=%d val=%u\n", lv.n, r, r2, got);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));

            auto run_phase = [&](bool sparse, bool with_bench, double &power, double &bench_ops, double &enc_cpu, std::string *dpm, double *mbps) {
                std::atomic<bool> stop{false};
                std::atomic<double> bench_cpu{0};
                std::atomic<uint64_t> iters{0};
                std::thread bt;
                Clk::time_point tb0 = Clk::now();
                if (with_bench) bt = std::thread([&] {
                    uint64_t h = 1469598103934665603ull, n = 0;
                    while (!stop.load(std::memory_order_relaxed)) {
                        for (int i = 0; i < 100000; i++) { h ^= i + n; h *= 1099511628211ull; h = (h << 13) | (h >> 51); }
                        n += 100000;
                    }
                    iters = n + (h & 1);
                    bench_cpu = thr_cpu();
                });
                std::vector<double> pw;
                std::thread pt([&] {
                    while (!stop) {
                        std::string s = slurp(hw + "/power1_average");
                        if (!s.empty()) pw.push_back(atof(s.c_str()) / 1e6);
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    }
                });
                const int N = sparse ? 40 : 600;
                const auto period = sparse ? std::chrono::milliseconds(250) : std::chrono::microseconds(16667);
                std::vector<double> us; us.reserve(N);
                enc->request_idr();
                double c0 = proc_cpu();
                auto start = Clk::now();
                size_t bytes = 0;
                for (int i = 0; i < N; i++) {
                    std::this_thread::sleep_until(start + period * i);
                    FrameParams fp; fp.qp = 26;
                    auto f = enc->encode(surf[i % 3], fp);
                    if (!f.ok()) { std::fprintf(stderr, "encode err %s\n", f.error().message.c_str()); break; }
                    if (i > 0 || sparse) { us.push_back(double(f.value().encode_us)); bytes += f.value().data.size(); }
                    if (dpm && (i == N / 4 || i == N / 2 || i == 3 * N / 4))
                        *dpm += "[" + current_level(devdir + "/pp_dpm_vclk") + current_level(devdir + "/pp_dpm_sclk") + current_level(devdir + "/pp_dpm_mclk") + current_level(devdir + "/pp_dpm_fclk") + "]";
                }
                double wall = std::chrono::duration<double>(Clk::now() - start).count();
                double c1 = proc_cpu();
                stop = true;
                if (with_bench) bt.join();
                pt.join();
                double total_cpu = c1 - c0;
                (void)tb0;
                double bcpu = with_bench ? bench_cpu.load() : 0; // thread CPU at exit == bench thread total (it only ran this loop)
                enc_cpu = (total_cpu - bcpu) / wall;
                bench_ops = with_bench ? double(iters.load()) / wall / 1e6 : 0;
                double s = 0; for (double v : pw) s += v; power = pw.empty() ? 0 : s / pw.size();
                if (mbps) *mbps = double(bytes) / wall / 1e6;
                return us;
            };
            LevelRes res{lv.n, lv.id, set_us, double(got), {}, {}, 0, 0, 0, 0, 0, "", 0};
            double dummy;
            auto up = run_phase(false, true, res.power_paced, res.bench_ops, res.enc_cpu_per_s, &res.dpm, &res.paced_mbps);
            res.paced = pct(up);
            std::this_thread::sleep_for(std::chrono::seconds(1));
            auto us = run_phase(true, false, res.power_sparse, dummy, res.sparse_cpu_per_s, nullptr, nullptr);
            res.sparse = pct(us);
            std::printf("%d,%s,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.1f,%.3f,%.4f,%.2f,%.2f,%.2f,%s\n", rep, lv.n, res.set_us, res.get_ok,
                        res.paced.p50, res.paced.p95, res.paced.max, res.sparse.p50, res.sparse.p95, res.sparse.max,
                        res.bench_ops, res.enc_cpu_per_s, res.sparse_cpu_per_s, res.power_paced, res.power_sparse, res.paced_mbps, res.dpm.c_str());
            std::fflush(stdout);
            amdgpu_cs_ctx_free(ctx); amdgpu_device_deinitialize(dev);
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    return 0;
}
