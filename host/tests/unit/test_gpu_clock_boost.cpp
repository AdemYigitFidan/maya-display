#include <gtest/gtest.h>

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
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
        dir = ::mkdtemp(tmpl);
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

TEST(ClockBoost, GovernorActiveAcquiresOnceIdleReleases) {
    int acquired = 0, undone = 0;
    ClockBoostGovernor g([&]() -> Result<ClockBoost> {
        ++acquired;
        return Ok(ClockBoost::make_for_test(BoostPath::Sysfs, [&] { ++undone; }));
    });
    EXPECT_EQ(g.active_path(), BoostPath::None);
    g.on_state_change(PacerState::Active);
    EXPECT_EQ(acquired, 1);
    EXPECT_EQ(g.active_path(), BoostPath::Sysfs);
    g.on_state_change(PacerState::Active);
    EXPECT_EQ(acquired, 1);
    g.on_state_change(PacerState::Idle);
    EXPECT_EQ(undone, 1);
    EXPECT_EQ(g.active_path(), BoostPath::None);
    g.on_state_change(PacerState::Idle); // idle while not held is harmless
    EXPECT_EQ(undone, 1);
    g.on_state_change(PacerState::Active);
    EXPECT_EQ(acquired, 2);
}

TEST(ClockBoost, GovernorKeepsToggleableBoostOpen) {
    int acquired = 0, undone = 0;
    std::vector<bool> toggles;
    {
        ClockBoostGovernor g([&]() -> Result<ClockBoost> {
            ++acquired;
            return Ok(ClockBoost::make_for_test(
                BoostPath::StablePstate, [&] { ++undone; },
                [&](bool on) -> Result<void> {
                    toggles.push_back(on);
                    return Ok();
                }));
        });
        g.on_state_change(PacerState::Active);
        EXPECT_EQ(g.active_path(), BoostPath::StablePstate);
        g.on_state_change(PacerState::Idle);
        EXPECT_EQ(g.active_path(), BoostPath::None);
        EXPECT_EQ(undone, 0); // context stays open
        g.on_state_change(PacerState::Active);
        g.on_state_change(PacerState::Active);
        EXPECT_EQ(acquired, 1);
        EXPECT_EQ(g.active_path(), BoostPath::StablePstate);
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
    int tries = 0;
    ClockBoostGovernor g([&]() -> Result<ClockBoost> {
        ++tries;
        return Err(EACCES, "denied");
    });
    for (int i = 0; i < 5; ++i)
        g.on_state_change(PacerState::Active);
    EXPECT_EQ(tries, 5);
    EXPECT_EQ(g.active_path(), BoostPath::None);
    EXPECT_EQ(g.logged_failures(), 1u); // throttled: one warning within the first second
    g.on_state_change(PacerState::Idle);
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
