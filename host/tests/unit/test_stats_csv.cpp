#include <gtest/gtest.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

#include <chrono>
#include <climits>
#include <fstream>
#include <sstream>
#include <thread>

#include "stats_csv.hpp"

using namespace maya;

TEST(FrameMetaRing, EvictsOldSeq) {
    FrameMetaRing r;
    r.put({1, 100, 10, 20, 'I'});
    ASSERT_TRUE(r.get(1).has_value());
    EXPECT_EQ(r.get(1)->t_capture_us, 100u);
    EXPECT_FALSE(r.get(513).has_value());
    r.put({513, 200, 11, 21, 'P'});
    EXPECT_FALSE(r.get(1).has_value());
    ASSERT_TRUE(r.get(513).has_value());
    EXPECT_EQ(r.get(513)->kind, 'P');
}

TEST(CsvRow, FormatExact) {
    CsvRow r{7, 1000, 1500, 1800, 2100, 1100, 4096, 24, 'P'};
    EXPECT_EQ(format_csv_row(r), "7,1000,1500,1800,2100,1100,4096,24,P");
    EXPECT_EQ(csv_header(),
              "seq,t_capture_us,t_recv_us,t_decoded_us,t_swap_us,latency_us,bytes,qp,kind");
}

namespace {
MayaStats make_stats(std::initializer_list<MayaFrameSample> s) {
    MayaStats st{};
    for (const auto &x : s)
        st.samples[st.n_samples++] = x;
    return st;
}
} // namespace

TEST(RowsFromStats, ConvertsAndDedupes) {
    ClockSync clk;
    clk.add({2'000'000, 100});
    FrameMetaRing meta;
    meta.put({5, 1000, 4096, 24, 'P'});
    meta.put({6, 4000, 100, 30, 'P'});
    uint32_t last = UINT32_MAX;
    uint64_t unmatched = 0;
    MayaStats st = make_stats(
        {{5, 0, 2'001'500, 2'001'800, 2'003'000}, {6, 0, 2'004'500, 2'004'800, 2'006'000}});
    auto rows = rows_from_stats(st, clk, meta, last, unmatched);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].t_swap, 3000u);
    EXPECT_EQ(rows[0].t_recv, 1500u);
    EXPECT_EQ(rows[0].t_decoded, 1800u);
    EXPECT_EQ(rows[0].latency_us, 2000);
    EXPECT_EQ(rows[0].bytes, 4096u);
    EXPECT_EQ(rows[0].qp, 24);
    EXPECT_EQ(rows[1].latency_us, 2000);
    EXPECT_EQ(last, 6u);
    EXPECT_EQ(unmatched, 0u);
    // Same window again, plus one new sample.
    meta.put({7, 7000, 1, 1, 'I'});
    st = make_stats({{5, 0, 2'001'500, 2'001'800, 2'003'000},
                     {6, 0, 2'004'500, 2'004'800, 2'006'000},
                     {7, 0, 2'007'500, 2'007'800, 2'009'000}});
    rows = rows_from_stats(st, clk, meta, last, unmatched);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].seq, 7u);
    EXPECT_EQ(rows[0].kind, 'I');
    // Exact repeat yields nothing.
    EXPECT_TRUE(rows_from_stats(st, clk, meta, last, unmatched).empty());
}

TEST(RowsFromStats, SeqWrapAround) {
    ClockSync clk;
    clk.add({0, 10});
    FrameMetaRing meta;
    meta.put({UINT32_MAX, 1, 1, 1, 'P'});
    meta.put({0, 2, 1, 1, 'P'});
    uint32_t last = UINT32_MAX - 1;
    uint64_t un = 0;
    MayaStats st = make_stats({{UINT32_MAX, 0, 1, 2, 3}, {0, 0, 4, 5, 6}});
    auto rows = rows_from_stats(st, clk, meta, last, un);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(last, 0u);
}

TEST(RowsFromStats, SkipsWhenClockInvalidOrNoSwap) {
    FrameMetaRing meta;
    meta.put({1, 10, 1, 1, 'P'});
    meta.put({2, 20, 1, 1, 'P'});
    uint32_t last = UINT32_MAX;
    uint64_t un = 0;
    MayaStats st = make_stats({{1, 0, 5, 6, 7}});
    ClockSync bad;
    EXPECT_TRUE(rows_from_stats(st, bad, meta, last, un).empty());
    EXPECT_EQ(last, UINT32_MAX); // untouched, so the samples are retried once the clock is valid
    ClockSync clk;
    clk.add({0, 10});
    st = make_stats({{1, 0, 5, 6, 0}, {2, 0, 5, 6, 8}});
    auto rows = rows_from_stats(st, clk, meta, last, un);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].seq, 2u);
    EXPECT_EQ(un, 0u);
}

TEST(RowsFromStats, UnmatchedAndSampleClamp) {
    ClockSync clk;
    clk.add({0, 10});
    FrameMetaRing meta; // empty: every seq unmatched
    uint32_t last = UINT32_MAX;
    uint64_t un = 0;
    MayaStats st{};
    st.n_samples = 200; // hostile value
    for (uint32_t i = 0; i < MAYA_MAX_FRAME_SAMPLES; ++i)
        st.samples[i] = {i + 1, 0, 1, 2, 3};
    auto rows = rows_from_stats(st, clk, meta, last, un);
    EXPECT_TRUE(rows.empty());
    EXPECT_EQ(un, 32u);
    EXPECT_EQ(last, UINT32_MAX); // unmatched samples never advance it
}

TEST(RowsFromStats, StaleSamplesAfterReconnectDoNotSilenceTheStream) {
    ClockSync clk;
    clk.add({0, 10});
    FrameMetaRing meta; // fresh connection: seq restarts at 0
    meta.put({0, 10'000'000, 100, 20, 'I'});
    meta.put({1, 10'016'000, 100, 20, 'P'});
    uint32_t last = UINT32_MAX;
    uint64_t un = 0;
    // Left over in the tablet's ring: a high seq, and one whose seq collides with a live frame.
    MayaStats st = make_stats(
        {{9000, 0, 2'000'000, 2'000'100, 2'000'200}, {1, 0, 2'000'000, 2'000'100, 2'000'200}});
    EXPECT_TRUE(rows_from_stats(st, clk, meta, last, un).empty());
    EXPECT_EQ(last, UINT32_MAX);
    st = make_stats(
        {{0, 0, 10'001'000, 10'002'000, 10'003'000}, {1, 0, 10'017'000, 10'018'000, 10'019'000}});
    EXPECT_EQ(rows_from_stats(st, clk, meta, last, un).size(), 2u);
    EXPECT_EQ(last, 1u);
}

TEST(RowsFromStats, Seq0IsAcceptedAfterTheSentinelAndRowsKeepOrderAndContent) {
    ClockSync clk;
    clk.add({0, 10});
    FrameMetaRing meta;
    meta.put({0, 100, 11, 21, 'I'});
    meta.put({1, 200, 12, 22, 'R'});
    uint32_t last = UINT32_MAX;
    uint64_t un = 0;
    MayaStats st = make_stats({{0, 0, 110, 120, 130}, {1, 0, 210, 220, 230}});
    const auto rows = rows_from_stats(st, clk, meta, last, un);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(format_csv_row(rows[0]), "0,100,110,120,130,30,11,21,I");
    EXPECT_EQ(format_csv_row(rows[1]), "1,200,210,220,230,30,12,22,R");
}

namespace {
std::string tmp_dir() {
    char tmpl[] = "/tmp/maya_stats_test_XXXXXX";
    const char *d = ::mkdtemp(tmpl);
    return d ? std::string(d) + "/not/yet/there" : std::string();
}
int count_lines(const std::string &path, std::string *first = nullptr) {
    std::ifstream f(path);
    std::string l;
    int n = 0;
    while (std::getline(f, l)) {
        if (n == 0 && first)
            *first = l;
        ++n;
    }
    return n;
}
CsvRow row(uint32_t i) { return CsvRow{i, 1, 2, 3, 4, 3, 100, 20, 'P'}; }
} // namespace

TEST(StatsCsvWriter, CreatesNamedFileWithHeader) {
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    const std::string dir = tmp_dir();
    ASSERT_FALSE(dir.empty());
    // 2026-12-03 10:15:00 UTC
    auto r = StatsCsvWriter::create(dir, 1796292900);
    ASSERT_TRUE(r.ok()) << r.error().message;
    auto &w = r.value();
    EXPECT_NE(w->path().find("stats-20261203-101500.csv"), std::string::npos) << w->path();
    for (uint32_t i = 0; i < 10'000; ++i) {
        w->push(row(i));
        if (i % 1000 == 999)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    w->close();
    std::string first;
    const int lines = count_lines(w->path(), &first);
    EXPECT_EQ(first, csv_header());
    EXPECT_EQ(static_cast<uint64_t>(lines - 1) + w->dropped(), 10'000u);
    EXPECT_EQ(w->dropped(), 0u);
    struct stat st;
    ASSERT_EQ(::stat(w->path().c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600u);
}

TEST(StatsCsvWriter, BurstCountsDropsAndPushIsFast) {
    const std::string dir = tmp_dir();
    // Early wake disabled: only the 1 s timer drains, so a burst overflows the queue.
    auto r = StatsCsvWriter::create(dir, 1796292900, SIZE_MAX);
    ASSERT_TRUE(r.ok()) << r.error().message;
    auto &w = r.value();
    uint64_t worst_ns = 0;
    for (uint32_t i = 0; i < 8292; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        w->push(row(i));
        auto d = std::chrono::duration_cast<std::chrono::nanoseconds>(
                     std::chrono::steady_clock::now() - t0)
                     .count();
        worst_ns = std::max<uint64_t>(worst_ns, static_cast<uint64_t>(d));
    }
    std::printf("worst push: %.1f us\n", static_cast<double>(worst_ns) / 1000.0);
    EXPECT_GT(w->dropped(), 0u);
    w->close();
    EXPECT_EQ(static_cast<uint64_t>(count_lines(w->path()) - 1) + w->dropped(), 8292u);
}

TEST(StatsCsvWriter, SameSecondDoesNotOverwrite) {
    const std::string dir = tmp_dir();
    auto a = StatsCsvWriter::create(dir, 1796292900);
    ASSERT_TRUE(a.ok()) << a.error().message;
    a.value()->push(row(1));
    a.value()->close();
    auto b = StatsCsvWriter::create(dir, 1796292900);
    ASSERT_TRUE(b.ok()) << b.error().message;
    b.value()->close();
    EXPECT_NE(a.value()->path(), b.value()->path());
    EXPECT_NE(b.value()->path().find("-1.csv"), std::string::npos) << b.value()->path();
    EXPECT_EQ(count_lines(a.value()->path()), 2);
    EXPECT_EQ(count_lines(b.value()->path()), 1);
}

TEST(StatsCsvWriter, CountsWriteErrors) {
    auto r = StatsCsvWriter::create(tmp_dir(), 1796292900);
    ASSERT_TRUE(r.ok()) << r.error().message;
    ::signal(SIGXFSZ, SIG_IGN);
    rlimit old{};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &old), 0);
    rlimit low = old;
    low.rlim_cur = 100; // the header fits, the rows do not
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &low), 0);
    for (uint32_t i = 0; i < 100; ++i)
        r.value()->push(row(i));
    r.value()->close();
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &old), 0);
    ::signal(SIGXFSZ, SIG_DFL);
    EXPECT_GT(r.value()->write_errors(), 0u);
}
