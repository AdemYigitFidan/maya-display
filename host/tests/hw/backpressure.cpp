// Backpressure: three 30 s hostd+testrecv segments (no throttle / 5 MB/s / 1 MB/s receiver) with
// 'Activity scroll'. K-14: no encoded frame is ever rejected, fps drops, latency does not grow.
// Needs the virtual output, drm.edid_firmware and a static desktop.
#include <gtest/gtest.h>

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
    long long recv_p99 = 0;
    long long first_third_p99 = 0, last_third_p99 = 0;
};

constexpr int kSegmentS = 30;

TEST(Backpressure, ThreeThrottleSegments) {
    const SegmentSpec specs[3] = {{"A", 0, 262144}, {"B", 5000000, 65536}, {"C", 1000000, 65536}};

    auto envr = hw::open_all();
    ASSERT_TRUE(envr.ok()) << envr.error().message;
    auto env = std::move(envr).value();
    hw::Activity::stop_stale();

    const uint16_t base = hw::test_port_base(28283, 100);
    SegmentResult res[3];
    for (int i = 0; i < 3; ++i) {
        const SegmentSpec &sp = specs[i];
        SCOPED_TRACE(std::string("segment ") + sp.name);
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
        // Skip the first 2 s (startup IDR / warm-up) of the first-third baseline.
        size_t skip = 0;
        while (skip < third && lat[skip].t_us < lat[0].t_us + 2000000)
            ++skip;
        res[i].first_third_p99 = hw::percentile_ll(hw::latencies(lat, skip, third), 0.99);
        res[i].last_third_p99 =
            hw::percentile_ll(hw::latencies(lat, lat.size() - third, lat.size()), 0.99);
        std::printf("segment %s: hostd_frames=%lld recv_frames=%lld p50=%lld p99=%lld "
                    "first_third_p99=%lld last_third_p99=%lld\n",
                    sp.name, hs.frames, rs.frames, rs.p50, rs.p99, res[i].first_third_p99,
                    res[i].last_third_p99);
    }

    ASSERT_GT(res[0].hostd_frames, 0);
    // B: a moderately slow receiver costs almost no frames and little latency.
    EXPECT_LT(res[1].recv_p99, 50000);
    EXPECT_GE(static_cast<double>(res[1].hostd_frames),
              0.8 * static_cast<double>(res[0].hostd_frames));
    // C: a very slow receiver reduces the frame rate but latency must not keep growing.
    EXPECT_LT(static_cast<double>(res[2].hostd_frames),
              0.9 * static_cast<double>(res[0].hostd_frames));
    EXPECT_LE(res[2].last_third_p99, res[2].first_third_p99 * 3 / 2 + 10000);
}

} // namespace
} // namespace maya
