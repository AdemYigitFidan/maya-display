#include <gtest/gtest.h>

#include <cstdlib>

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "gpu_clock_boost.hpp"

namespace maya {
namespace {

const char *kG5Table = "0: 800Mhz *\n1: 800Mhz *\n2: 1200Mhz\n3: 1309Mhz\n4: 1440Mhz\n"
                       "5: 1600Mhz\n6: 2057Mhz\n7: 2400Mhz\n";

std::string slurp(const std::filesystem::path &p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    return s;
}

void spit(const std::filesystem::path &p, const std::string &s) {
    std::ofstream f(p, std::ios::trunc);
    f << s;
}

struct FakeSysfs {
    std::filesystem::path dir;
    FakeSysfs() {
        char tmpl[] = "/tmp/maya_boost_XXXXXX";
        if (!::mkdtemp(tmpl))
            std::abort();
        dir = tmpl;
        spit(dir / "power_dpm_force_performance_level", "auto\n");
        spit(dir / "pp_dpm_vclk", kG5Table);
    }
    ~FakeSysfs() {
        std::error_code ec;
        std::filesystem::permissions(dir / "power_dpm_force_performance_level",
                                     std::filesystem::perms::owner_all, ec);
        std::filesystem::remove_all(dir, ec);
    }
    std::string level() const { return slurp(dir / "power_dpm_force_performance_level"); }
    std::string vclk() const { return slurp(dir / "pp_dpm_vclk"); }
};

TEST(ClockBoost, ParseVclkTable) {
    auto a = parse_vclk_table(kG5Table);
    ASSERT_TRUE(a.ok());
    EXPECT_EQ(a.value(), 7);
    auto b = parse_vclk_table("0: 2400Mhz\n1: 800Mhz\n");
    ASSERT_TRUE(b.ok());
    EXPECT_EQ(b.value(), 0);
    EXPECT_FALSE(parse_vclk_table("").ok());
    EXPECT_FALSE(parse_vclk_table("garbage\nno units here\n").ok());
}

TEST(ClockBoost, SysfsAcquireWritesManualAndTopVclk) {
    FakeSysfs fs;
    auto b = ClockBoost::acquire_sysfs(fs.dir.string());
    ASSERT_TRUE(b.ok()) << b.error().message;
    EXPECT_EQ(b.value().path(), BoostPath::Sysfs);
    EXPECT_EQ(fs.level(), "manual");
    EXPECT_EQ(fs.vclk(), "7");
}

TEST(ClockBoost, SysfsReleaseRestoresAuto) {
    FakeSysfs fs;
    {
        auto b = ClockBoost::acquire_sysfs(fs.dir.string());
        ASSERT_TRUE(b.ok());
        b.value().release();
        EXPECT_EQ(fs.level(), "auto");
        EXPECT_EQ(b.value().path(), BoostPath::None);
        spit(fs.dir / "power_dpm_force_performance_level", "manual\n");
        b.value().release(); // second release is a no-op
        EXPECT_EQ(fs.level(), "manual");
        spit(fs.dir / "power_dpm_force_performance_level", "auto\n");
    }
    spit(fs.dir / "pp_dpm_vclk", kG5Table); // the fake file kept "7"; real sysfs keeps the table
    {
        auto b = ClockBoost::acquire_sysfs(fs.dir.string());
        ASSERT_TRUE(b.ok());
        EXPECT_EQ(fs.level(), "manual");
    } // destructor
    EXPECT_EQ(fs.level(), "auto");
}

TEST(ClockBoost, SysfsMissingOrUnwritable) {
    FakeSysfs fs;
    std::filesystem::remove(fs.dir / "pp_dpm_vclk");
    std::filesystem::remove(fs.dir / "power_dpm_force_performance_level");
    auto m = ClockBoost::acquire_sysfs(fs.dir.string());
    ASSERT_FALSE(m.ok());
    EXPECT_EQ(m.error().code, ENOENT);

    if (::geteuid() == 0)
        GTEST_SKIP() << "root ignores file modes";
    spit(fs.dir / "power_dpm_force_performance_level", "auto\n");
    spit(fs.dir / "pp_dpm_vclk", kG5Table);
    ::chmod((fs.dir / "power_dpm_force_performance_level").c_str(), 0444);
    auto ro = ClockBoost::acquire_sysfs(fs.dir.string());
    ASSERT_FALSE(ro.ok());
    EXPECT_EQ(ro.error().code, EACCES);
    ::chmod((fs.dir / "power_dpm_force_performance_level").c_str(), 0644);

    // Half-way failure: level written, vclk not writable -> level is rolled back to auto.
    ::chmod((fs.dir / "pp_dpm_vclk").c_str(), 0444);
    auto half = ClockBoost::acquire_sysfs(fs.dir.string());
    ASSERT_FALSE(half.ok());
    EXPECT_EQ(half.error().code, EACCES);
    EXPECT_EQ(fs.level(), "auto");
    ::chmod((fs.dir / "pp_dpm_vclk").c_str(), 0644);
}

template <class Pred> bool wait_until(Pred p, int timeout_ms = 2000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!p()) {
        if (std::chrono::steady_clock::now() > end)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Short real-time hold so tests with the real clock stay fast.
ClockBoostGovernor::Options quick(uint64_t hold_us = 0) {
    ClockBoostGovernor::Options o;
    o.release_hold_us = hold_us;
    return o;
}

// Injectable clock for the hysteresis tests.
struct FakeClock {
    std::atomic<uint64_t> t{1'000'000};
    std::function<uint64_t()> fn() {
        return [this] { return t.load(); };
    }
};

TEST(ClockBoost, HysteresisPureStateMachine) {
    ReleaseHysteresis h(2'000'000);
    EXPECT_FALSE(h.want_boost(0));
    EXPECT_FALSE(h.on_state(PacerState::Idle, 0)); // idle while released: nothing to do
    EXPECT_TRUE(h.on_state(PacerState::Active, 10));
    EXPECT_TRUE(h.want_boost(10));
    EXPECT_FALSE(h.time_to_release(10).has_value());
    EXPECT_TRUE(h.on_state(PacerState::Idle, 100));
    EXPECT_TRUE(h.want_boost(100 + 1'999'999)); // 1.9999 s: still held
    EXPECT_EQ(h.time_to_release(100 + 1'900'000).value(), 100'000u);
    EXPECT_TRUE(h.on_state(PacerState::Active, 100 + 1'900'000)); // cancelled
    EXPECT_TRUE(h.on_state(PacerState::Idle, 3'000'000));
    EXPECT_FALSE(h.on_state(PacerState::Idle, 3'500'000)); // hold keeps its original start
    EXPECT_FALSE(h.want_boost(3'000'000 + 2'000'000));     // exactly 2.0 s: released
    EXPECT_FALSE(h.time_to_release(6'000'000).has_value());
}

TEST(ClockBoost, GovernorActiveAcquiresOnceIdleReleases) {
    std::atomic<int> acquired{0}, undone{0};
    {
        ClockBoostGovernor g(
            [&]() -> Result<ClockBoost> {
                ++acquired;
                return Ok(ClockBoost::make_for_test(BoostPath::Sysfs, [&] { ++undone; }));
            },
            quick());
        EXPECT_EQ(g.active_path(), BoostPath::None);
        g.on_state_change(PacerState::Active);
        ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::Sysfs; }));
        g.on_state_change(PacerState::Active);
        g.on_state_change(PacerState::Idle); // hold 0: released
        ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::None; }));
        EXPECT_EQ(acquired, 1);
        EXPECT_EQ(undone, 1);
        g.on_state_change(PacerState::Active);
        ASSERT_TRUE(wait_until([&] { return acquired == 2; }));
    }
    EXPECT_EQ(undone, 2); // destructor releases
}

TEST(ClockBoost, GovernorKeepsToggleableBoostOpen) {
    std::atomic<int> acquired{0}, undone{0};
    std::mutex m;
    std::vector<bool> toggles;
    {
        ClockBoostGovernor g(
            [&]() -> Result<ClockBoost> {
                ++acquired;
                return Ok(ClockBoost::make_for_test(
                    BoostPath::StablePstate, [&] { ++undone; },
                    [&](bool on) -> Result<void> {
                        std::lock_guard<std::mutex> lk(m);
                        toggles.push_back(on);
                        return Ok();
                    },
                    PstateLevel::Standard));
            },
            quick());
        g.on_state_change(PacerState::Active);
        ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
        EXPECT_EQ(g.active_level(), PstateLevel::Standard);
        g.on_state_change(PacerState::Idle);
        ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::None; }));
        EXPECT_EQ(undone, 0); // context stays open
        g.on_state_change(PacerState::Active);
        g.on_state_change(PacerState::Active);
        ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
        EXPECT_EQ(acquired, 1);
        std::lock_guard<std::mutex> lk(m);
        EXPECT_EQ(toggles, (std::vector<bool>{false, true}));
    }
    EXPECT_EQ(undone, 1); // destructor ends it
}

TEST(ClockBoost, SetBoostNotSupportedWithoutToggle) {
    auto b = ClockBoost::make_for_test(BoostPath::Sysfs, [] {});
    auto r = b.set_boost(false);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOTSUP);
}

TEST(ClockBoost, GovernorAcquireFailureIsNonFatal) {
    std::atomic<int> tries{0};
    ClockBoostGovernor g(
        [&]() -> Result<ClockBoost> {
            ++tries;
            return Err(EACCES, "denied");
        },
        quick());
    for (int i = 1; i <= 5; ++i) {
        g.on_state_change(PacerState::Active); // each Active retries after a failure
        ASSERT_TRUE(wait_until([&] { return tries == i; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); // let the helper settle
    }
    EXPECT_EQ(g.active_path(), BoostPath::None);
    EXPECT_EQ(g.logged_failures(), 1u); // throttled: one warning within the first second
    g.on_state_change(PacerState::Idle);
}

// Hysteresis through the governor with an injected clock.
TEST(ClockBoost, GovernorReleaseHysteresis) {
    FakeClock c;
    std::atomic<int> off{0}, on{0};
    ClockBoostGovernor::Options o;
    o.clock = c.fn();
    ClockBoostGovernor g(
        [&]() -> Result<ClockBoost> {
            return Ok(ClockBoost::make_for_test(
                BoostPath::StablePstate, [] {},
                [&](bool b) -> Result<void> {
                    ++(b ? on : off);
                    return Ok();
                }));
        },
        o);
    g.on_state_change(PacerState::Active);
    ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
    // Idle 1.9 s, then Active again: no off was ever requested.
    g.on_state_change(PacerState::Idle);
    c.t += 1'900'000;
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(g.active_path(), BoostPath::StablePstate);
    g.on_state_change(PacerState::Active);
    c.t += 5'000'000; // Active stays: still no release
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(off, 0);
    EXPECT_EQ(g.active_path(), BoostPath::StablePstate);
    // Idle 2.0 s: released.
    g.on_state_change(PacerState::Idle);
    c.t += 1'999'999;
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(off, 0);
    c.t += 1;
    ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::None; }));
    EXPECT_EQ(off, 1);
    EXPECT_EQ(on, 0); // the initial boost came from acquire, never an extra toggle-on
}

// Latest wins: a burst of Active/Idle notifications while a slow op runs coalesces.
TEST(ClockBoost, GovernorLatestWinsCoalesces) {
    std::atomic<int> calls{0};
    std::atomic<bool> last_on{false};
    ClockBoostGovernor g(
        [&]() -> Result<ClockBoost> {
            return Ok(ClockBoost::make_for_test(
                BoostPath::StablePstate, [] {},
                [&](bool b) -> Result<void> {
                    ++calls;
                    last_on = b;
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    return Ok();
                }));
        },
        quick());
    g.on_state_change(PacerState::Active);
    ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
    g.on_state_change(PacerState::Idle); // helper starts toggle(false) (40 ms)
    ASSERT_TRUE(wait_until([&] { return calls == 1; }));
    for (int i = 0; i < 50; ++i) { // flapping while the op is running
        g.on_state_change(PacerState::Active);
        g.on_state_change(PacerState::Idle);
    }
    g.on_state_change(PacerState::Active); // latest wanted state: on
    ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    EXPECT_EQ(calls, 2); // one off, one on: the flapping produced no extra ioctls
    EXPECT_TRUE(last_on);
}

// The capture-thread call must never wait for the (slow) ioctl.
TEST(ClockBoost, GovernorCaptureThreadNeverWaitsForSlowOp) {
    std::atomic<int> calls{0};
    ClockBoostGovernor g(
        [&]() -> Result<ClockBoost> {
            std::this_thread::sleep_for(std::chrono::milliseconds(15)); // slow acquire
            return Ok(ClockBoost::make_for_test(
                BoostPath::StablePstate, [] {},
                [&](bool) -> Result<void> {
                    ++calls;
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    return Ok();
                }));
        },
        quick());
    uint64_t worst = 0;
    auto timed = [&](PacerState s) {
        const auto t0 = std::chrono::steady_clock::now();
        g.on_state_change(s);
        const auto d = std::chrono::steady_clock::now() - t0;
        worst = std::max<uint64_t>(
            worst, static_cast<uint64_t>(
                       std::chrono::duration_cast<std::chrono::microseconds>(d).count()));
    };
    timed(PacerState::Active);
    ASSERT_TRUE(wait_until([&] { return g.active_path() == BoostPath::StablePstate; }));
    for (int i = 0; i < 4; ++i) {
        timed(PacerState::Idle);
        timed(PacerState::Active);
    }
    EXPECT_LT(worst, 1000u) << "on_state_change blocked for " << worst << " us";
    EXPECT_GE(g.last_toggle_us(), 0u);
}

TEST(ClockBoost, PstateLevelFallbackMinSclkToStandard) {
    std::vector<PstateLevel> tried;
    auto reject_min = [&](PstateLevel l) -> Result<void> {
        tried.push_back(l);
        if (l == PstateLevel::MinSclk)
            return Err(EINVAL, "min_sclk rejected");
        return Ok();
    };
    auto r = choose_pstate_level(PstateLevel::MinSclk, reject_min);
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value(), PstateLevel::Standard);
    EXPECT_EQ(tried, (std::vector<PstateLevel>{PstateLevel::MinSclk, PstateLevel::Standard}));

    tried.clear();
    auto ok = choose_pstate_level(PstateLevel::MinSclk, [&](PstateLevel l) -> Result<void> {
        tried.push_back(l);
        return Ok();
    });
    ASSERT_TRUE(ok.ok());
    EXPECT_EQ(ok.value(), PstateLevel::MinSclk);
    EXPECT_EQ(tried.size(), 1u);

    // PEAK (explicit) and STANDARD never fall back; both failing is an error.
    tried.clear();
    auto peak = choose_pstate_level(PstateLevel::Peak, [&](PstateLevel l) -> Result<void> {
        tried.push_back(l);
        return Err(EPERM, "no");
    });
    EXPECT_FALSE(peak.ok());
    EXPECT_EQ(tried, (std::vector<PstateLevel>{PstateLevel::Peak}));
    auto both = choose_pstate_level(PstateLevel::MinSclk,
                                    [](PstateLevel) -> Result<void> { return Err(EPERM, "no"); });
    EXPECT_FALSE(both.ok());
}

TEST(ClockBoost, AutoPolicyFallbackOrder) {
    int sp = 0, sy = 0, undo = 0;
    auto ok = [&](BoostPath p) {
        return [&, p]() -> Result<ClockBoost> {
            return Ok(ClockBoost::make_for_test(p, [&] { ++undo; }));
        };
    };
    auto fail = [](int e) { return [e]() -> Result<ClockBoost> { return Err(e, "nope"); }; };
    {
        auto sp_ok = [&]() -> Result<ClockBoost> {
            ++sp;
            return ok(BoostPath::StablePstate)();
        };
        auto sy_ok = [&]() -> Result<ClockBoost> {
            ++sy;
            return ok(BoostPath::Sysfs)();
        };
        auto r = choose_path(sp_ok, sy_ok);
        ASSERT_TRUE(r.ok());
        EXPECT_EQ(r.value().path(), BoostPath::StablePstate);
        EXPECT_EQ(sp, 1);
        EXPECT_EQ(sy, 0);
    }
    {
        auto r = choose_path(fail(EPERM), ok(BoostPath::Sysfs));
        ASSERT_TRUE(r.ok());
        EXPECT_EQ(r.value().path(), BoostPath::Sysfs);
    }
    {
        auto r = choose_path(fail(EPERM), fail(EACCES));
        ASSERT_TRUE(r.ok());
        EXPECT_EQ(r.value().path(), BoostPath::None);
    }
}

} // namespace
} // namespace maya
