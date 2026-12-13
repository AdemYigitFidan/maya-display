// HostdLocal10Min: maya-hostd (no_adb) streams to maya-testrecv over loopback for MAYA_SOAK_S
// seconds (default 600) with a 30 s active / 30 s idle scroll cycle. Needs the virtual output,
// drm.edid_firmware and a static desktop; run by the controller with the user.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "hostd_proc.hpp"
#include "hw_common.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

int soak_seconds() {
    const char *e = std::getenv("MAYA_SOAK_S");
    const long v = (e && *e) ? std::strtol(e, nullptr, 10) : 600;
    return v >= 20 ? static_cast<int>(v) : 600;
}

struct Sample {
    int t_s;
    std::optional<int> fds;
    std::optional<long long> rss_kib;
};

TEST(HostdLocal10Min, Soak) {
    const int soak_s = soak_seconds();
    constexpr int kCycleS = 30;
    std::printf("soak: %d s (MAYA_SOAK_S)\n", soak_s);

    // Declaration order = reverse destruction: children are killed first, then the guard
    // switches the virtual output OFF.
    auto envr = hw::open_all();
    ASSERT_TRUE(envr.ok()) << envr.error().message;
    auto env = std::move(envr).value();
    hw::Activity::stop_stale();
    hw::Activity activity;
    hw::HostdRun run;

    const uint16_t base = hw::test_port_base();
    std::string err;
    ASSERT_TRUE(activity.start("scroll"));
    ASSERT_TRUE(run.start("soak", base, static_cast<uint16_t>(base + 1), 0, 262144, err)) << err;
    std::printf("artifacts: %s\n", run.dir.c_str());
    ASSERT_TRUE(run.wait_streaming(30000)) << "hostd never reached streaming:\n"
                                           << hw::read_file(run.hostd_log) << "\nrecv:\n"
                                           << hw::read_file(run.recv_log);

    std::vector<Sample> samples;
    bool active = true;
    for (int t = 0; t < soak_s; ++t) {
        const bool want_active = (t / kCycleS) % 2 == 0;
        if (want_active != active) {
            if (want_active)
                ASSERT_TRUE(activity.start("scroll"));
            else
                activity.stop();
            active = want_active;
        }
        if (t % 10 == 0) {
            samples.push_back(
                {t, hw::proc_fd_count(run.hostd.pid()), hw::proc_rss_kib(run.hostd.pid())});
            const auto &s = samples.back();
            std::printf("t=%3d s fds=%d rss_kib=%lld\n", t, s.fds.value_or(-1),
                        s.rss_kib.value_or(-1));
        }
        ASSERT_TRUE(run.hostd.running()) << "hostd died early:\n" << hw::read_file(run.hostd_log);
        ASSERT_TRUE(run.recv.running()) << "testrecv died early:\n" << hw::read_file(run.recv_log);
        std::this_thread::sleep_for(1s);
    }
    activity.stop();

    const auto exits = run.shutdown();
    ASSERT_TRUE(exits.hostd.has_value()) << "hostd did not exit after SIGTERM";
    ASSERT_TRUE(exits.recv.has_value()) << "testrecv did not exit after hostd's BYE";
    const std::string hlog = hw::read_file(run.hostd_log);
    const std::string rlog = hw::read_file(run.recv_log);
    EXPECT_EQ(*exits.hostd, 0) << hlog;
    EXPECT_EQ(*exits.recv, 0) << rlog;

    const auto rs = hw::parse_recv_summary(rlog);
    ASSERT_TRUE(rs.found) << rlog;
    const long long frames_min = std::min(1000, 20 * soak_s);
    EXPECT_EQ(rs.seq_gaps, 0);
    EXPECT_GT(rs.frames, frames_min);
    EXPECT_EQ(rs.bye, 1);

    const auto hs = hw::parse_hostd_summary(hlog);
    ASSERT_TRUE(hs.found) << hlog;
    EXPECT_EQ(hs.rejected, 0);
    EXPECT_EQ(hlog.find(" ERROR "), std::string::npos) << hlog;
    EXPECT_EQ(hlog.find("write failed"), std::string::npos) << hlog;

    // End-to-end latency from testrecv's own CSV (t_recv - t_capture, same monotonic clock).
    const auto lat = hw::read_csv(run.lat_csv, "seq", "latency_us");
    ASSERT_FALSE(lat.empty()) << "empty lat csv " << run.lat_csv;
    const auto all = hw::latencies(lat, 0, lat.size());
    const long long p50 = hw::percentile_ll(all, 0.5);
    const long long p99 = hw::percentile_ll(all, 0.99);
    std::printf("latency_us: p50=%lld p99=%lld (n=%zu) frames=%lld\n", p50, p99, all.size(),
                rs.frames);
    EXPECT_LT(p99, 30000);

    // fd / RSS stability after the warm-up window.
    const int warm_s = std::min(60, soak_s / 2);
    int fd_min = 1 << 30, fd_max = -1, fd_n = 0;
    long long rss_first = -1, rss_last = -1;
    for (const auto &s : samples) {
        if (s.t_s < warm_s)
            continue;
        if (s.fds) {
            fd_min = std::min(fd_min, *s.fds);
            fd_max = std::max(fd_max, *s.fds);
            ++fd_n;
        }
        if (s.rss_kib) {
            if (rss_first < 0)
                rss_first = *s.rss_kib;
            rss_last = *s.rss_kib;
        }
    }
    if (fd_n >= 2) {
        EXPECT_LE(fd_max - fd_min, 2) << "hostd fd count drifted";
    } else {
        // A setcap'd (non-dumpable) hostd hides /proc/<pid>/fd from this process.
        std::fprintf(stderr,
                     "WARNING: hostd /proc/<pid>/fd unreadable: fd-stability NOT checked\n");
        EXPECT_EQ(std::getenv("MAYA_REQUIRE_FD"), nullptr)
            << "MAYA_REQUIRE_FD set but fd unreadable";
    }
    ASSERT_GE(rss_first, 0) << "no VmRSS samples after warm-up";
    EXPECT_LE(rss_last - rss_first, 8 * 1024)
        << "hostd RSS grew by " << (rss_last - rss_first) << " KiB after warm-up";

    // Stats CSV written by the host from the tablet's STATS messages.
    std::string csv = hs.csv_path;
    if (csv.empty() || !std::filesystem::exists(csv)) {
        csv.clear();
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(run.stats_dir, ec))
            if (e.path().filename().string().rfind("stats-", 0) == 0)
                csv = e.path().string();
    }
    ASSERT_FALSE(csv.empty()) << "no stats-*.csv in " << run.stats_dir;
    const auto rows = hw::read_csv(csv, "seq", "latency_us");
    // STATS carries at most MAYA_MAX_FRAME_SAMPLES (32) frames per second.
    EXPECT_GE(rows.size(), static_cast<size_t>(std::min(1000, 8 * soak_s)));
    long long prev = -1;
    size_t negative = 0, unordered = 0;
    for (const auto &r : rows) {
        negative += r.latency_us < 0;
        unordered += r.seq <= prev;
        prev = r.seq;
    }
    EXPECT_EQ(negative, 0u);
    EXPECT_EQ(unordered, 0u);

    // Teardown: the virtual output is OFF again (a forced-off connector reads "disconnected").
    EXPECT_NE(hw::read_status(env->status_path), "connected") << env->status_path;
}

} // namespace
} // namespace maya
