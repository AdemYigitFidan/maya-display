// Backpressure: three 30 s hostd+testrecv segments (no throttle / 1.25x / 0.25x the segment-A byte
// rate) with 'Activity scroll'. The throttles derive from the measured A rate because the scroll
// load is light (~120 KB/s) and fixed MB/s limits never bind. K-14: no encoded frame is ever
// rejected, fps drops, latency does not grow. Needs the virtual output, drm.edid_firmware and a
// static desktop.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "hostd_proc.hpp"
#include "hw_common.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

struct SegmentSpec {
    const char *name;
    uint64_t throttle_bps; // bytes per second (testrecv --throttle-bps)
    int rcvbuf;
};

struct SegmentResult {
    long long hostd_frames = 0;
    double rate_bps = 0;
    long long recv_p99 = 0;
    long long first_third_p99 = 0, last_third_p99 = 0;
    long long steady_p99 = 0; // p99 over AUs received after the start-up IDR drain
};

constexpr int kSegmentS = 30;

TEST(Backpressure, ThreeThrottleSegments) {
    SegmentSpec specs[3] = {{"A", 0, 262144}, {"B", 0, 65536}, {"C", 0, 65536}};
    constexpr double kMinActiveBps = 32.0 * 1024, kMinThrottleBps = 16.0 * 1024;

    auto envr = hw::open_all();
    ASSERT_TRUE(envr.ok()) << envr.error().message;
    auto env = std::move(envr).value();
    hw::Activity::stop_stale();

    const uint16_t base = hw::test_port_base(28283, 100);
    SegmentResult res[3];
    for (int i = 0; i < 3; ++i) {
        const SegmentSpec &sp = specs[i];
        SCOPED_TRACE(std::string("segment ") + sp.name);
        if (i > 0) {
            ASSERT_GT(res[0].rate_bps, 0.0);
            const double mult = i == 1 ? 1.25 : 0.25;
            specs[i].throttle_bps =
                static_cast<uint64_t>(std::max(kMinThrottleBps, mult * res[0].rate_bps));
            std::printf("segment %s throttle: %llu B/s (%.2f x A rate %.0f B/s)\n", sp.name,
                        static_cast<unsigned long long>(specs[i].throttle_bps), mult,
                        res[0].rate_bps);
        }
        // hostd + testrecv first; the scroll activity starts only once the virtual output is
        // enabled (an earlier xterm would land on eDP). Children die before the activity stops.
        hw::Activity activity;
        hw::HostdRun run;
        std::string err;
        ASSERT_TRUE(run.start(std::string("bp_") + sp.name, static_cast<uint16_t>(base + 2 * i),
                              static_cast<uint16_t>(base + 2 * i + 1), sp.throttle_bps, sp.rcvbuf,
                              err))
            << err;
        std::printf("segment %s artifacts: %s\n", sp.name, run.dir.c_str());
        ASSERT_TRUE(run.wait_streaming(30000)) << hw::read_file(run.hostd_log);
        ASSERT_TRUE(env->wait_output_enabled(10000)) << "virtual output never became active";
        ASSERT_TRUE(activity.start("scroll"));

        for (int t = 0; t < kSegmentS; ++t) {
            ASSERT_TRUE(run.hostd.running()) << hw::read_file(run.hostd_log);
            ASSERT_TRUE(run.recv.running()) << hw::read_file(run.recv_log);
            std::this_thread::sleep_for(1s);
        }
        activity.stop();
        const auto exits = run.shutdown();
        ASSERT_TRUE(exits.hostd.has_value()) << "hostd did not exit after SIGTERM";
        ASSERT_TRUE(exits.recv.has_value()) << "testrecv did not exit";
        const std::string hlog = hw::read_file(run.hostd_log);
        const std::string rlog = hw::read_file(run.recv_log);
        EXPECT_EQ(*exits.hostd, 0) << hlog;
        EXPECT_EQ(*exits.recv, 0) << rlog;
        const auto rs = hw::parse_recv_summary(rlog);
        const auto hs = hw::parse_hostd_summary(hlog);
        ASSERT_TRUE(rs.found) << rlog;
        ASSERT_TRUE(hs.found) << hlog;
        EXPECT_EQ(rs.seq_gaps, 0);
        EXPECT_EQ(rs.bye, 1) << "testrecv did not see BYE (stream cut mid-frame?)";
        EXPECT_EQ(hs.write_errors, 0);
        {
            // Segment-local fd stability from hostd's own health lines (10 s apart).
            const auto health = hw::parse_health(hlog);
            long long lo = 1 << 30, hi = -1;
            for (const auto &h : health) {
                lo = std::min(lo, h.fds);
                hi = std::max(hi, h.fds);
            }
            ASSERT_GE(health.size(), 2u) << hlog;
            EXPECT_LE(hi - lo, 2) << "hostd fd count drifted";
        }
        EXPECT_EQ(hw::read_status(env->status_path), "disconnected") << "output left ON";
        EXPECT_EQ(hs.rejected, 0) << "an encoded frame was rejected (K-14)";
        EXPECT_EQ(hlog.find("write failed"), std::string::npos) << hlog;
        EXPECT_EQ(hlog.find(" ERROR "), std::string::npos) << hlog;

        const auto lat = hw::read_csv(run.lat_csv, "seq", "latency_us");
        ASSERT_FALSE(lat.empty());
        const size_t third = lat.size() / 3;
        res[i].hostd_frames = hs.frames;
        res[i].recv_p99 = rs.p99;
        res[i].rate_bps = static_cast<double>(rs.bytes) / kSegmentS;
        if (i == 0) {
            ASSERT_GE(res[0].rate_bps, kMinActiveBps)
                << "activity too light: segment A rate " << res[0].rate_bps
                << " B/s < 32 KiB/s, throttles would not be meaningful";
        }
        // Skip the first 2 s (startup IDR / warm-up) of the first-third baseline.
        size_t skip = 0;
        while (skip < third && lat[skip].t_us < lat[0].t_us + 2000000)
            ++skip;
        res[i].first_third_p99 = hw::percentile_ll(hw::latencies(lat, skip, third), 0.99);
        res[i].last_third_p99 =
            hw::percentile_ll(hw::latencies(lat, lat.size() - third, lat.size()), 0.99);
        // Steady state: skip the start-up drain. The first AU is a large IDR (hundreds of KB).
        // At the artificial throttle (~100 KB/s) it takes seconds to drain and every AU queued
        // behind it inherits that delay; on the real USB 2 link (~24 MB/s) the same IDR drains
        // in ~15 ms. So the latency of the steady state, not of the drain, is what the
        // moderately-slow-receiver check must judge.
        {
            const auto sizes = hw::read_csv(run.lat_csv, "seq", "bytes"); // latency_us := bytes
            const long long idr_bytes = sizes.empty() ? 0 : sizes[0].latency_us;
            long long drain_us = 5000000;
            if (sp.throttle_bps > 0)
                drain_us = std::max(drain_us,
                                    idr_bytes * 1000000 / static_cast<long long>(sp.throttle_bps) +
                                        1000000);
            std::vector<long long> steady;
            for (const auto &r : lat)
                if (r.t_us >= lat[0].t_us + drain_us)
                    steady.push_back(r.latency_us);
            ASSERT_FALSE(steady.empty()) << "no AUs after the " << drain_us << " us drain window";
            res[i].steady_p99 = hw::percentile_ll(steady, 0.99);
            std::printf("segment %s: first_idr_bytes=%lld drain_window_us=%lld steady_n=%zu\n",
                        sp.name, idr_bytes, drain_us, steady.size());
        }
        std::printf("segment %s: hostd_frames=%lld recv_frames=%lld p50=%lld p99=%lld "
                    "steady_p99=%lld first_third_p99=%lld last_third_p99=%lld\n",
                    sp.name, hs.frames, rs.frames, rs.p50, rs.p99, res[i].steady_p99,
                    res[i].first_third_p99, res[i].last_third_p99);
    }

    ASSERT_GT(res[0].hostd_frames, 0);
    // B: a moderately slow receiver costs almost no frames and little latency once the start-up
    // IDR has drained (see the steady-state window above). Full-run p99 is printed for reference.
    std::printf("B full-run p99=%lld us, steady-state p99=%lld us\n", res[1].recv_p99,
                res[1].steady_p99);
    EXPECT_LT(res[1].steady_p99, 50000);
    EXPECT_GE(static_cast<double>(res[1].hostd_frames),
              0.8 * static_cast<double>(res[0].hostd_frames));
    // C: a very slow receiver reduces the frame rate but latency must not keep growing.
    EXPECT_LT(static_cast<double>(res[2].hostd_frames),
              0.9 * static_cast<double>(res[0].hostd_frames));
    EXPECT_LE(res[2].last_third_p99, res[2].first_third_p99 * 3 / 2 + 10000);
}

} // namespace
} // namespace maya
