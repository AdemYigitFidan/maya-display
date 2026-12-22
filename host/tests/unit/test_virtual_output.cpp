#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "clock.hpp"
#include "output_stamp.hpp"
#include "randr_event_worker.hpp"
#include "virtual_output.hpp"

using maya::IRandr;
using maya::Mode;
using maya::Ok;
using maya::OutputInfo;
using maya::randr_name_for;
using maya::Result;
using maya::VirtualOutputDeps;
using Vo = maya::VirtualOutput;
using namespace std::chrono_literals;

namespace {

std::string read_file(const std::string &p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
void write_file(const std::string &p, const std::string &s) {
    std::ofstream f(p, std::ios::trunc);
    f << s;
}
std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    return s;
}

Mode m(uint32_t id, uint16_t w, uint16_t h, bool pref = false) {
    return Mode{id, w, h, 60.0, pref};
}

// Shared, test-visible state of the fake (the fake itself is owned by VirtualOutput).
struct FakeState {
    std::string status_path;
    std::string dp_name = "DisplayPort-4";
    bool connected = false, active = false;
    bool mutter_configures = false;  // becomes active once connected
    int queries_until_connected = 0; // queries after status==on before connected
    std::vector<Mode> dp_modes{m(10, 640, 480), m(11, 2944, 1840, true)};
    std::optional<Mode> current = m(11, 2944, 1840, true);
    int edp_x = 0, edp_w = 1920;
    std::vector<std::string> log;
    std::string status_at_disable;
    int active_on_current_call = 0; // the CRTC becomes active at this non-probing query
    std::vector<std::pair<std::string, std::string>> props;
    std::string changed_name = "DisplayPort-4";
    int list_calls = 0, probe_calls = 0, current_calls = 0;
};

struct FakeRandr : IRandr {
    explicit FakeRandr(FakeState &s) : s_(s) {}
    Result<std::vector<OutputInfo>> list_outputs() override {
        ++s_.probe_calls;
        return snapshot();
    }
    Result<std::vector<OutputInfo>> list_outputs_current() override {
        if (++s_.current_calls == s_.active_on_current_call)
            s_.active = true;
        return snapshot();
    }
    Result<std::vector<OutputInfo>> snapshot() {
        ++s_.list_calls;
        // sysfs-like: write(2) at offset 0 without O_TRUNC leaves a stale tail ("onf"), so match
        // on the prefix like the real kernel attribute does.
        std::string st = trim(read_file(s_.status_path));
        if (st.rfind("off", 0) == 0) {
            s_.connected = false;
            s_.active = false;
        } else if (st.rfind("on", 0) == 0 && !s_.connected) {
            if (s_.queries_until_connected-- <= 0) {
                s_.connected = true;
                if (s_.mutter_configures)
                    s_.active = true;
            }
        }
        std::vector<OutputInfo> v;
        v.push_back(OutputInfo{
            "eDP-1", true, true, s_.edp_x, 0, m(1, static_cast<uint16_t>(s_.edp_w), 1080), {}});
        v.push_back(OutputInfo{s_.dp_name, s_.connected, s_.active,
                               s_.active ? s_.edp_x + s_.edp_w : 0, 0,
                               s_.active ? s_.current : std::nullopt,
                               s_.connected ? s_.dp_modes : std::vector<Mode>{}});
        return Ok(std::move(v));
    }
    Result<void> enable_output(std::string_view name, uint32_t mode_id, int32_t x,
                               int32_t y) override {
        s_.log.push_back("enable:" + std::string(name) + ":" + std::to_string(mode_id) + ":" +
                         std::to_string(x) + ":" + std::to_string(y));
        s_.active = true;
        return Ok();
    }
    Result<void> disable_output(std::string_view name) override {
        s_.log.push_back("disable:" + std::string(name));
        s_.status_at_disable = trim(read_file(s_.status_path));
        s_.active = false;
        return Ok();
    }
    Result<void> set_enum_property(std::string_view name, std::string_view prop,
                                   std::string_view value) override {
        s_.props.emplace_back(std::string(name) + "/" + std::string(prop), std::string(value));
        return Ok();
    }
    std::optional<std::string> output_changed(const xcb_generic_event_t &) override {
        if (s_.changed_name.empty())
            return std::nullopt;
        return s_.changed_name;
    }
    FakeState &s_;
};

struct VirtualOutput : ::testing::Test {
    std::string dir, status;
    FakeState st;
    void SetUp() override {
        char tmpl[] = "/tmp/maya_vo_XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        dir = tmpl;
        status = dir + "/status";
        write_file(status, ""); // sysfs-like: writes overwrite from offset 0 (no O_TRUNC)
        st.status_path = status;
    }
    void TearDown() override {
        ::chmod(status.c_str(), 0600);
        ::unlink(status.c_str());
        ::rmdir(dir.c_str());
    }
    Result<Vo> make(std::chrono::milliseconds grace = 5ms, std::chrono::milliseconds conn = 20ms) {
        VirtualOutputDeps d;
        d.connector = "DP-5";
        d.status_path = status;
        d.randr = std::make_unique<FakeRandr>(st);
        d.poll_interval = 1ms;
        d.connect_timeout = conn;
        d.mutter_grace = grace;
        d.cooldown = 0ms;
        d.min_enabled = 0ms;
        return Vo::create(std::move(d));
    }
};

} // namespace

TEST_F(VirtualOutput, RandrNameMapping) {
    EXPECT_EQ(randr_name_for("DP-5"), "DisplayPort-4");
    EXPECT_EQ(randr_name_for("DP-1"), "DisplayPort-0");
    EXPECT_EQ(randr_name_for("eDP-1"), "");
    EXPECT_EQ(randr_name_for("HDMI-A-1"), "");
    EXPECT_EQ(randr_name_for("DP-"), "");
    EXPECT_EQ(randr_name_for("DP-x"), "");
}

TEST_F(VirtualOutput, CreateRejectsUnmappableConnector) {
    VirtualOutputDeps d;
    d.connector = "eDP-1";
    d.status_path = status;
    d.randr = std::make_unique<FakeRandr>(st);
    auto r = Vo::create(std::move(d));
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, EINVAL);
}

TEST_F(VirtualOutput, EnableWritesOnThenWaitsForConnected) {
    st.queries_until_connected = 2;
    st.mutter_configures = true;
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    auto r = vo.value().enable();
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(trim(read_file(status)), "on");
    EXPECT_GE(st.list_calls, 3);
}

TEST_F(VirtualOutput, EnableLetsMutterConfigure) {
    st.mutter_configures = true;
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    EXPECT_TRUE(st.log.empty());
}

TEST_F(VirtualOutput, EnableConfiguresRightOfEdpWhenMutterDoesNot) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    auto r = vo.value().enable();
    ASSERT_TRUE(r.ok()) << r.error().message;
    ASSERT_EQ(st.log.size(), 1u);
    EXPECT_EQ(st.log[0], "enable:DisplayPort-4:11:1920:0");
}

TEST_F(VirtualOutput, EnableIsIdempotent) {
    st.connected = st.active = true;
    write_file(status, "connected\n");
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    EXPECT_EQ(read_file(status), "connected\n");
    EXPECT_TRUE(st.log.empty());
}

TEST_F(VirtualOutput, EnableTimesOutWhenNeverConnected) {
    st.queries_until_connected = 1000000;
    auto vo = make(5ms, 10ms);
    ASSERT_TRUE(vo.ok());
    auto r = vo.value().enable();
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ETIMEDOUT);
}

TEST_F(VirtualOutput, DisableDisablesRandrBeforeSysfsOff) {
    st.connected = st.active = true;
    write_file(status, "on");
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    auto r = vo.value().disable();
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(st.status_at_disable, "on");
    EXPECT_EQ(trim(read_file(status)), "off");
    EXPECT_EQ(read_file(status).find("detect"), std::string::npos);
    ASSERT_EQ(st.log.size(), 1u);
    EXPECT_EQ(st.log[0], "disable:DisplayPort-4");
}

TEST_F(VirtualOutput, DisableIsIdempotentWhenAlreadyOff) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().disable().ok());
    EXPECT_EQ(read_file(status), "");
    EXPECT_TRUE(st.log.empty());
}

TEST_F(VirtualOutput, ConnectedReadsSysfs) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    write_file(status, "connected\n");
    EXPECT_TRUE(vo.value().connected());
    write_file(status, "disconnected\n");
    EXPECT_FALSE(vo.value().connected());
    ::unlink(status.c_str());
    EXPECT_FALSE(vo.value().connected());
    write_file(status, "x"); // so TearDown cleanup is uniform
}

TEST_F(VirtualOutput, ModesAndCurrentMode) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    auto bad = vo.value().modes();
    ASSERT_FALSE(bad.ok());
    EXPECT_EQ(bad.error().code, ENODEV);
    EXPECT_EQ(vo.value().current_mode().error().code, ENODEV);

    st.connected = st.active = true;
    auto ms = vo.value().modes();
    ASSERT_TRUE(ms.ok());
    ASSERT_EQ(ms.value().size(), 2u);
    EXPECT_EQ(ms.value()[1].width, 2944);
    auto cur = vo.value().current_mode();
    ASSERT_TRUE(cur.ok());
    EXPECT_EQ(cur.value().height, 1840);
}

TEST_F(VirtualOutput, SetTearfreeUsesEnumProperty) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().set_tearfree(true).ok());
    ASSERT_TRUE(vo.value().set_tearfree(false).ok());
    ASSERT_EQ(st.props.size(), 2u);
    EXPECT_EQ(st.props[0].first, "DisplayPort-4/TearFree");
    EXPECT_EQ(st.props[0].second, "on");
    EXPECT_EQ(st.props[1].second, "off");
}

TEST_F(VirtualOutput, ModeChangeCallbackFiresOnlyOnChange) {
    st.connected = st.active = true;
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    std::vector<Mode> seen;
    vo.value().set_mode_change_callback([&](const Mode &mm) { seen.push_back(mm); });
    xcb_generic_event_t ev{};

    vo.value().on_randr_event(ev); // unchanged
    EXPECT_TRUE(seen.empty());

    st.current = m(12, 1472, 920);
    vo.value().on_randr_event(ev);
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0].width, 1472);
    vo.value().on_randr_event(ev); // same mode again
    EXPECT_EQ(seen.size(), 1u);

    st.current = m(13, 1000, 600);
    st.changed_name = "DisplayPort-0"; // another output
    vo.value().on_randr_event(ev);
    EXPECT_EQ(seen.size(), 1u);
    st.changed_name.clear(); // not a RandR notify
    vo.value().on_randr_event(ev);
    EXPECT_EQ(seen.size(), 1u);
}

TEST_F(VirtualOutput, EnableFailsWithHintWhenStatusNotWritable) {
    if (geteuid() == 0)
        GTEST_SKIP() << "root bypasses file permissions";
    ASSERT_EQ(::chmod(status.c_str(), 0444), 0);
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    auto r = vo.value().enable();
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, EACCES);
    EXPECT_NE(r.error().message.find("70-maya-mirror"), std::string::npos);
}

// ---- Event relevance / refresh (S08 Task 8) ----

namespace {

struct CountState {
    std::atomic<int> probe_calls{0}, current_calls{0};
    std::mutex mu;
    std::optional<Mode> current = m(11, 2944, 1840, true);
    std::string changed_name = "DisplayPort-4";
    int current_sleep_ms = 0;
    std::optional<Mode> get() {
        std::lock_guard<std::mutex> lk(mu);
        return current;
    }
    void set(Mode x) {
        std::lock_guard<std::mutex> lk(mu);
        current = x;
    }
};

struct CountingRandr : IRandr {
    explicit CountingRandr(CountState &s) : s_(s) {}
    Result<std::vector<OutputInfo>> list_outputs() override {
        ++s_.probe_calls;
        return snapshot();
    }
    Result<std::vector<OutputInfo>> list_outputs_current() override {
        ++s_.current_calls;
        if (s_.current_sleep_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(s_.current_sleep_ms));
        return snapshot();
    }
    Result<void> enable_output(std::string_view, uint32_t, int32_t, int32_t) override {
        return Ok();
    }
    Result<void> disable_output(std::string_view) override { return Ok(); }
    Result<void> set_enum_property(std::string_view, std::string_view, std::string_view) override {
        return Ok();
    }
    std::optional<std::string> output_changed(const xcb_generic_event_t &) override {
        if (s_.changed_name.empty())
            return std::nullopt;
        return s_.changed_name;
    }
    Result<std::vector<OutputInfo>> snapshot() {
        std::vector<OutputInfo> v;
        v.push_back(OutputInfo{"DisplayPort-4", true, true, 1920, 0, s_.get(), {}});
        return Ok(std::move(v));
    }
    CountState &s_;
};

Result<Vo> make_counting(CountState &s) {
    VirtualOutputDeps d;
    d.connector = "DP-5";
    d.status_path = "/nonexistent/status";
    d.randr = std::make_unique<CountingRandr>(s);
    return Vo::create(std::move(d));
}

} // namespace

TEST(VirtualOutputEvents, EventRelevantFiltersWithoutXRoundTrip) {
    CountState s;
    auto vo = make_counting(s);
    ASSERT_TRUE(vo.ok());
    int p0 = s.probe_calls, c0 = s.current_calls; // create() seeds the cache
    xcb_generic_event_t ev{};
    s.changed_name = "DisplayPort-0";
    EXPECT_FALSE(vo.value().event_relevant(ev));
    s.changed_name = "DisplayPort-4";
    EXPECT_TRUE(vo.value().event_relevant(ev));
    s.changed_name = "*";
    EXPECT_TRUE(vo.value().event_relevant(ev));
    s.changed_name.clear();
    EXPECT_FALSE(vo.value().event_relevant(ev));
    EXPECT_EQ(s.probe_calls.load(), p0);
    EXPECT_EQ(s.current_calls.load(), c0);
}

TEST(VirtualOutputEvents, RefreshUsesCurrentNotProbe) {
    CountState s;
    auto vo = make_counting(s);
    ASSERT_TRUE(vo.ok());
    std::vector<Mode> seen;
    vo.value().set_mode_change_callback([&](const Mode &mm) { seen.push_back(mm); });
    int p0 = s.probe_calls, c0 = s.current_calls;
    s.set(m(12, 1472, 920));
    vo.value().refresh_mode();
    EXPECT_EQ(s.current_calls.load(), c0 + 1);
    EXPECT_EQ(s.probe_calls.load(), p0);
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0].width, 1472);
    vo.value().refresh_mode(); // same mode again
    EXPECT_EQ(seen.size(), 1u);
}

TEST(RandrEventWorker, PostDoesNotBlock) {
    CountState s;
    s.current_sleep_ms = 200;
    auto vo = make_counting(s);
    ASSERT_TRUE(vo.ok());
    xcb_generic_event_t ev{};
    {
        maya::RandrEventWorker w(vo.value());
        const int c0 = s.current_calls;
        w.post(ev);
        while (s.current_calls == c0) // the 200 ms refresh is now in flight
            std::this_thread::sleep_for(1ms);
        uint64_t t0 = maya::now_us();
        for (int i = 0; i < 5; ++i)
            w.post(ev);
        uint64_t dt = maya::now_us() - t0;
        EXPECT_LT(dt, 100'000u) << "post() blocked for " << dt << " us";
    } // dtor waits for the in-flight refresh and joins
}

TEST(RandrEventWorker, PostsDuringARefreshCollapseIntoOneMore) {
    CountState s;
    s.current_sleep_ms = 100;
    auto vo = make_counting(s);
    ASSERT_TRUE(vo.ok());
    xcb_generic_event_t ev{};
    const int c0 = s.current_calls;
    {
        maya::RandrEventWorker w(vo.value());
        w.post(ev);
        while (s.current_calls == c0)
            std::this_thread::sleep_for(1ms);
        for (int i = 0; i < 50; ++i)
            w.post(ev);
        std::this_thread::sleep_for(400ms);
    }
    EXPECT_EQ(s.current_calls - c0, 2);
}

TEST(RandrEventWorker, CoalescesBurst) {
    CountState s;
    s.current_sleep_ms = 5;
    auto vo = make_counting(s);
    ASSERT_TRUE(vo.ok());
    std::mutex mu;
    std::vector<Mode> seen;
    vo.value().set_mode_change_callback([&](const Mode &mm) {
        std::lock_guard<std::mutex> lk(mu);
        seen.push_back(mm);
    });
    int c0 = s.current_calls;
    xcb_generic_event_t ev{};
    {
        maya::RandrEventWorker w(vo.value());
        s.set(m(12, 1472, 920));
        for (int i = 0; i < 50; ++i)
            w.post(ev);
        s.changed_name = "DisplayPort-0"; // irrelevant events must not wake the worker
        for (int i = 0; i < 50; ++i)
            w.post(ev);
        std::this_thread::sleep_for(100ms);
    }
    int refreshes = s.current_calls.load() - c0;
    EXPECT_GE(refreshes, 1);
    EXPECT_LE(refreshes, 3);
    std::lock_guard<std::mutex> lk(mu);
    ASSERT_GE(seen.size(), 1u);
    EXPECT_EQ(seen.back().width, 1472);
}

// ---- Mutter DisplayConfig lifecycle (S08 Task 11b) ----

namespace {

using maya::DcApplyLogical;
using maya::DcLogical;
using maya::DcMode;
using maya::DcMonitor;
using maya::DcState;

DcMode dmode(const char *id, uint32_t w, uint32_t h, bool cur = false, bool pref = false) {
    DcMode d;
    d.id = id;
    d.width = w;
    d.height = h;
    d.refresh = 60;
    d.current = cur;
    d.preferred = pref;
    return d;
}

// eDP-1 1920x1080@144 enabled at 0,0 (primary); DisplayPort-4 listed but not in a logical monitor.
DcState edp_only_state() {
    DcState s;
    s.serial = 7;
    s.monitors.push_back(DcMonitor{"eDP-1",
                                   {dmode("1920x1080@144.001", 1920, 1080, true, true),
                                    dmode("1920x1080@60.000", 1920, 1080)}});
    s.monitors.push_back(DcMonitor{
        "DisplayPort-4",
        {dmode("1024x768@60.000", 1024, 768), dmode("2944x1840@59.949", 2944, 1840, false, true)}});
    DcLogical lm;
    lm.primary = true;
    lm.connectors = {"eDP-1"};
    s.logical.push_back(lm);
    return s;
}

struct FakeDc : maya::IDisplayConfig {
    DcState state;
    int get_calls = 0, apply_calls = 0;
    int polls_until_listed = 0;
    bool fail_apply = false;
    int fail_applies = 0; // reject this many applies as stale-serial, bumping the serial
    bool dbus_down = false;
    bool dp_listed = true;
    bool track_logical = false; // apply() also updates state.logical
    bool apply_does_not_activate = false;
    std::vector<std::string> status_at_apply;
    FakeState *rs = nullptr; // on apply, make the RandR fake active/inactive
    std::vector<std::vector<DcApplyLogical>> applied;
    Result<DcState> get_current_state() override {
        ++get_calls;
        DcState s = state;
        if (!dp_listed || get_calls <= polls_until_listed)
            s.monitors.erase(
                std::remove_if(s.monitors.begin(), s.monitors.end(),
                               [](const DcMonitor &m) { return m.connector == "DisplayPort-4"; }),
                s.monitors.end());
        return Ok(std::move(s));
    }
    Result<void> apply(uint32_t serial, const std::vector<DcApplyLogical> &l) override {
        ++apply_calls;
        if (dbus_down)
            return maya::Err(ENOTCONN, "bus gone");
        if (fail_applies > 0) {
            --fail_applies;
            ++state.serial; // Mutter changed config meanwhile
            return maya::Err(EIO, "stale serial");
        }
        if (fail_apply)
            return maya::Err(EIO, "apply failed");
        EXPECT_EQ(serial, state.serial);
        applied.push_back(l);
        if (rs)
            status_at_apply.push_back(trim(read_file(rs->status_path)));
        if (track_logical) {
            state.logical.clear();
            for (const auto &lm : l) {
                DcLogical d;
                d.x = lm.x;
                d.y = lm.y;
                d.primary = lm.primary;
                for (const auto &mm : lm.monitors)
                    d.connectors.push_back(mm.first);
                state.logical.push_back(d);
            }
        }
        bool has_dp = false;
        for (const auto &lm : l)
            for (const auto &mm : lm.monitors)
                has_dp |= mm.first == "DisplayPort-4";
        if (rs && !apply_does_not_activate) {
            rs->active = has_dp;
            for (const auto &lm : l)
                for (const auto &mm : lm.monitors)
                    if (mm.first == "DisplayPort-4")
                        for (const auto &md : state.monitors[1].modes)
                            if (md.id == mm.second)
                                rs->current = Mode{md.width == 2944 ? 11u : 10u,
                                                   static_cast<uint16_t>(md.width),
                                                   static_cast<uint16_t>(md.height), 60.0, false};
        }
        return Ok();
    }
};

} // namespace

TEST(MutterConfig, EnableConfigKeepsEdpAndAddsRightOfIt) {
    auto r = maya::build_enable_config(edp_only_state(), "DisplayPort-4", 2944, 1840);
    ASSERT_TRUE(r.ok()) << r.error().message;
    ASSERT_EQ(r.value().size(), 2u);
    const auto &edp = r.value()[0];
    EXPECT_EQ(edp.x, 0);
    EXPECT_TRUE(edp.primary);
    ASSERT_EQ(edp.monitors.size(), 1u);
    EXPECT_EQ(edp.monitors[0].first, "eDP-1");
    EXPECT_EQ(edp.monitors[0].second, "1920x1080@144.001"); // current mode kept
    const auto &dp = r.value()[1];
    EXPECT_EQ(dp.x, 1920);
    EXPECT_EQ(dp.y, 0);
    EXPECT_FALSE(dp.primary);
    EXPECT_EQ(dp.scale, 1.0);
    ASSERT_EQ(dp.monitors.size(), 1u);
    EXPECT_EQ(dp.monitors[0].second, "2944x1840@59.949");
}

TEST(MutterConfig, EnableConfigFallsBackToPreferredAndUsesGlobalScaleAndRightmostEdge) {
    DcState s = edp_only_state();
    s.logical[0].scale = 2.0; // 1920x1080 at scale 2 -> 960 logical px wide
    auto r = maya::build_enable_config(s, "DisplayPort-4", 800, 600); // no such mode
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value()[1].x, 960);
    EXPECT_EQ(r.value()[1].scale, 2.0);
    EXPECT_EQ(r.value()[1].monitors[0].second, "2944x1840@59.949"); // preferred
    // wanted == 0 -> preferred as well; a non-preferred wanted mode is honoured.
    auto r2 = maya::build_enable_config(s, "DisplayPort-4", 1024, 768);
    ASSERT_TRUE(r2.ok());
    EXPECT_EQ(r2.value()[1].monitors[0].second, "1024x768@60.000");
}

TEST(MutterConfig, EnableConfigErrors) {
    EXPECT_FALSE(maya::build_enable_config(edp_only_state(), "DisplayPort-9", 0, 0).ok());
    DcState none = edp_only_state();
    none.logical.clear();
    EXPECT_FALSE(maya::build_enable_config(none, "DisplayPort-4", 0, 0).ok());
}

TEST(MutterConfig, DisableConfigDropsConnectorAndKeepsTheRest) {
    DcState s = edp_only_state();
    s.monitors[1].modes[1].current = true;
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    s.logical.push_back(lm);
    auto r = maya::build_disable_config(s, "DisplayPort-4");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.value().size(), 1u);
    EXPECT_EQ(r.value()[0].monitors[0].first, "eDP-1");
    EXPECT_TRUE(r.value()[0].primary);
    DcState only_dp = s;
    only_dp.logical.erase(only_dp.logical.begin());
    EXPECT_FALSE(maya::build_disable_config(only_dp, "DisplayPort-4").ok());
}

TEST(MutterConfig, StateQueries) {
    DcState s = edp_only_state();
    EXPECT_TRUE(maya::state_has_monitor(s, "DisplayPort-4"));
    EXPECT_FALSE(maya::state_has_logical(s, "DisplayPort-4"));
    EXPECT_TRUE(maya::state_has_logical(s, "eDP-1"));
}

TEST(Cooldown, RemainingArithmetic) {
    using maya::cooldown_remaining_us;
    EXPECT_EQ(cooldown_remaining_us(std::nullopt, 1000, 5'000'000), 0u);
    EXPECT_EQ(cooldown_remaining_us(100, 100, 5'000'000), 5'000'000u);
    EXPECT_EQ(cooldown_remaining_us(100, 2'000'100, 5'000'000), 3'000'000u);
    EXPECT_EQ(cooldown_remaining_us(100, 5'000'100, 5'000'000), 0u);
    EXPECT_EQ(cooldown_remaining_us(100, 9'000'000, 5'000'000), 0u);
    EXPECT_EQ(cooldown_remaining_us(5000, 100, 5'000'000), 5'000'000u); // clock went backwards
    EXPECT_EQ(maya::kReenableCooldown, 5000ms);
}

struct VirtualOutputDc : VirtualOutput {
    FakeDc *dc = nullptr;
    Result<Vo> make_dc(std::chrono::milliseconds conn = 200ms, std::chrono::milliseconds cool = 0ms,
                       std::chrono::milliseconds min_up = 0ms, std::string stamps = "") {
        VirtualOutputDeps d;
        d.connector = "DP-5";
        d.status_path = status;
        d.randr = std::make_unique<FakeRandr>(st);
        auto f = std::make_unique<FakeDc>();
        f->state = edp_only_state();
        f->rs = &st;
        dc = f.get();
        d.display_config = std::move(f);
        d.poll_interval = 1ms;
        d.connect_timeout = conn;
        d.activate_timeout = 50ms;
        d.cooldown = cool;
        d.min_enabled = min_up;
        d.stamp_dir = stamps;
        d.wanted_width = 2944;
        d.wanted_height = 1840;
        return Vo::create(std::move(d));
    }
};

TEST_F(VirtualOutputDc, EnableProbesOnceAndAppliesMutterConfig) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    dc->polls_until_listed = 3;
    int p0 = st.probe_calls;
    auto r = vo.value().enable();
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(trim(read_file(status)), "on");
    EXPECT_EQ(st.probe_calls - p0, 1) << "exactly one probing list_outputs per enable";
    EXPECT_GE(dc->get_calls, 4);
    ASSERT_EQ(dc->apply_calls, 1);
    EXPECT_TRUE(st.log.empty()) << "RandR SetCrtcConfig must not be used with Mutter";
    EXPECT_EQ(dc->applied[0].back().x, 1920);
}

TEST_F(VirtualOutputDc, EnableAcceptsMutterAutoEnable) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    dc->state.logical.push_back(lm);
    st.mutter_configures = true;
    ASSERT_TRUE(vo.value().enable().ok());
    EXPECT_EQ(dc->apply_calls, 0);
}

TEST_F(VirtualOutputDc, EnableTimesOutWhenMutterNeverListsIt) {
    auto vo = make_dc(20ms);
    ASSERT_TRUE(vo.ok());
    dc->dp_listed = false;
    auto r = vo.value().enable();
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ETIMEDOUT);
}

TEST_F(VirtualOutputDc, EnableReportsApplyFailure) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    dc->fail_apply = true;
    EXPECT_FALSE(vo.value().enable().ok());
    EXPECT_EQ(dc->apply_calls, 3); // re-read + retry
}

TEST_F(VirtualOutputDc, PollingNeverProbes) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    int p0 = st.probe_calls;
    for (int i = 0; i < 20; ++i) {
        ASSERT_TRUE(vo.value().current_mode().ok());
        ASSERT_TRUE(vo.value().modes().ok());
    }
    EXPECT_EQ(st.probe_calls, p0);
}

TEST_F(VirtualOutputDc, DisableUsesMutterThenSysfsOffThenOneProbe) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    // Mutter now has it enabled.
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    dc->state.logical.push_back(lm);
    dc->state.monitors[1].modes[1].current = true;
    int p0 = st.probe_calls;
    ASSERT_TRUE(vo.value().disable().ok());
    EXPECT_EQ(dc->apply_calls, 2);
    EXPECT_EQ(dc->applied.back().size(), 1u);
    EXPECT_TRUE(st.log.empty()) << "no RandR off when Mutter handled it";
    EXPECT_EQ(trim(read_file(status)), "off");
    EXPECT_EQ(st.probe_calls - p0, 1);
}

TEST_F(VirtualOutputDc, EnableWaitsForCooldownAfterDisable) {
    auto vo = make_dc(200ms, 150ms);
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    dc->state.logical.push_back(lm);
    dc->state.monitors[1].modes[1].current = true;
    ASSERT_TRUE(vo.value().disable().ok());
    dc->state.logical.pop_back();
    uint64_t t0 = maya::now_us();
    auto r = vo.value().enable();
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_GE(maya::now_us() - t0, 140'000u);
}

TEST_F(VirtualOutputDc, CooldownIsStopAware) {
    auto vo = make_dc(200ms, 5000ms);
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    dc->state.logical.push_back(lm);
    dc->state.monitors[1].modes[1].current = true;
    ASSERT_TRUE(vo.value().disable().ok());
    std::atomic<bool> stop{true};
    uint64_t t0 = maya::now_us();
    auto r = vo.value().enable(&stop);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ECANCELED);
    EXPECT_LT(maya::now_us() - t0, 500'000u);
}

TEST_F(VirtualOutput, FallbackEnableProbesExactlyOnce) {
    st.mutter_configures = true;
    st.queries_until_connected = 3;
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    int p0 = st.probe_calls;
    ASSERT_TRUE(vo.value().enable().ok());
    EXPECT_EQ(st.probe_calls - p0, 1);
}

// Manual smoke of the GVariant parsing on a real GNOME session: read-only GetCurrentState.
TEST(MutterConfigSmoke, GetCurrentStateParses) {
    const char *e = std::getenv("MAYA_DBUS_SMOKE");
    if (!e || std::string(e) != "1")
        GTEST_SKIP() << "set MAYA_DBUS_SMOKE=1 to query the live Mutter (read-only)";
    auto dc = maya::make_mutter_display_config();
    ASSERT_TRUE(dc.ok()) << dc.error().message;
    auto st = dc.value()->get_current_state();
    ASSERT_TRUE(st.ok()) << st.error().message;
    for (const auto &m : st.value().monitors) {
        std::fprintf(stderr, "monitor %s: %zu modes\n", m.connector.c_str(), m.modes.size());
        for (const auto &md : m.modes)
            if (md.current || md.preferred)
                std::fprintf(stderr, "  %s %ux%u cur=%d pref=%d\n", md.id.c_str(), md.width,
                             md.height, md.current, md.preferred);
    }
    for (const auto &lm : st.value().logical)
        std::fprintf(stderr, "logical +%d+%d scale=%.2f primary=%d connectors=%zu\n", lm.x, lm.y,
                     lm.scale, lm.primary, lm.connectors.size());
    EXPECT_FALSE(st.value().monitors.empty());
}

TEST(OutputStamp, RoundTripGarbageAndFuture) {
    char tmpl[] = "/tmp/maya_stamp_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const std::string base = tmpl, dir = base + "/maya-mirror";

    EXPECT_FALSE(maya::read_stamp(dir, "s", 100).has_value()); // missing dir/file
    ASSERT_TRUE(maya::write_stamp(dir, "s", 42));
    struct stat sb {};
    ASSERT_EQ(::stat(dir.c_str(), &sb), 0);
    EXPECT_EQ(sb.st_mode & 0777, 0700u);
    EXPECT_EQ(maya::read_stamp(dir, "s", 100), std::optional<uint64_t>(42));
    ASSERT_TRUE(maya::write_stamp(dir, "s", 43)); // atomic replace, no stray temp files
    EXPECT_EQ(maya::read_stamp(dir, "s", 100), std::optional<uint64_t>(43));
    EXPECT_FALSE(maya::read_stamp(dir, "s", 40).has_value()); // from the future: pre-reboot value
    write_file(dir + "/g", "not a number\n");
    EXPECT_FALSE(maya::read_stamp(dir, "g", 100).has_value());
    write_file(dir + "/g", "-5\n");
    EXPECT_FALSE(maya::read_stamp(dir, "g", 100).has_value());
    write_file(dir + "/g", "");
    EXPECT_FALSE(maya::read_stamp(dir, "g", 100).has_value());
    EXPECT_FALSE(maya::write_stamp("", "s", 1));
    ::unlink((dir + "/s").c_str());
    ::unlink((dir + "/g").c_str());
    ::rmdir(dir.c_str());
    ::rmdir(base.c_str());
}

TEST_F(VirtualOutputDc, CooldownAppliesAcrossInstancesViaStamp) {
    char tmpl[] = "/tmp/maya_stamp_XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const std::string base = tmpl, dir = base + "/maya-mirror";
    {
        auto a = make_dc(200ms, 150ms, 0ms, dir);
        ASSERT_TRUE(a.ok());
        ASSERT_TRUE(a.value().enable().ok());
        DcLogical lm;
        lm.x = 1920;
        lm.connectors = {"DisplayPort-4"};
        dc->state.logical.push_back(lm);
        dc->state.monitors[1].modes[1].current = true;
        ASSERT_TRUE(a.value().disable().ok());
    }
    st = FakeState{};
    st.status_path = status;
    write_file(status, "");
    auto b = make_dc(200ms, 150ms, 0ms, dir); // a NEW instance, as in a new ctest process
    ASSERT_TRUE(b.ok());
    uint64_t t0 = maya::now_us();
    ASSERT_TRUE(b.value().enable().ok());
    EXPECT_GE(maya::now_us() - t0, 140'000u);
    ::unlink((dir + "/output-last-disable").c_str());
    ::unlink((dir + "/output-last-enable").c_str());
    ::rmdir(dir.c_str());
    ::rmdir(base.c_str());
}

TEST_F(VirtualOutputDc, DisableWaitsForMinimumEnabledTime) {
    auto vo = make_dc(200ms, 0ms, 150ms);
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    uint64_t t0 = maya::now_us();
    ASSERT_TRUE(vo.value().disable().ok());
    EXPECT_GE(maya::now_us() - t0, 100'000u);
}

namespace {
void mutter_has_dp(FakeDc &dc) {
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    dc.state.logical.push_back(lm);
    dc.state.monitors[1].modes[1].current = true;
}
} // namespace

TEST_F(VirtualOutputDc, DisableRetriesStaleSerialAndNeverTouchesRandr) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    mutter_has_dp(*dc);
    int applies0 = dc->apply_calls;
    dc->fail_applies = 1;
    ASSERT_TRUE(vo.value().disable().ok());
    EXPECT_EQ(dc->apply_calls - applies0, 2);
    EXPECT_TRUE(st.log.empty()) << "RandR must not be used while D-Bus is healthy";
    EXPECT_EQ(trim(read_file(status)), "off");
}

TEST_F(VirtualOutputDc, DisableDoesNotFallBackToRandrOnRejectedApply) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    mutter_has_dp(*dc);
    dc->fail_apply = true;
    ASSERT_TRUE(vo.value().disable().ok()); // logs ERROR, continues to sysfs off
    EXPECT_TRUE(st.log.empty());
    EXPECT_EQ(trim(read_file(status)), "off");
}

TEST_F(VirtualOutputDc, DisableFallsBackToRandrOnlyWhenDbusIsDown) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    mutter_has_dp(*dc);
    dc->dbus_down = true;
    ASSERT_TRUE(vo.value().disable().ok());
    ASSERT_EQ(st.log.size(), 1u);
    EXPECT_EQ(st.log[0], "disable:DisplayPort-4");
}

TEST_F(VirtualOutputDc, SetModeUsesMutterWithSameLayoutAndRetries) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    ASSERT_TRUE(vo.value().enable().ok());
    mutter_has_dp(*dc);
    st.dp_modes = {m(10, 1024, 768), m(11, 2944, 1840, true)};
    st.current = m(11, 2944, 1840, true);
    dc->fail_applies = 1;
    int a0 = dc->apply_calls;
    auto r = vo.value().set_mode(1024, 768);
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(dc->apply_calls - a0, 2);
    const auto &cfg = dc->applied.back();
    ASSERT_EQ(cfg.size(), 2u); // layout kept: eDP + DisplayPort-4
    EXPECT_EQ(cfg[0].monitors[0].second, "1920x1080@144.001");
    EXPECT_EQ(cfg[1].monitors[0].second, "1024x768@60.000");
    EXPECT_TRUE(st.log.empty());
    EXPECT_EQ(vo.value().current_mode().value().width, 1024);
    EXPECT_FALSE(vo.value().set_mode(640, 480).ok()); // not offered
}

TEST_F(VirtualOutput, SetModeFallsBackToRandrWithoutDbus) {
    st.connected = st.active = true;
    st.dp_modes = {m(10, 640, 480), m(11, 2944, 1840, true)};
    st.current = m(11, 2944, 1840, true);
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    // The fake RandR does not model mode switches; the call must reach enable_output.
    auto r = vo.value().set_mode(640, 480);
    ASSERT_EQ(st.log.size(), 1u);
    EXPECT_EQ(st.log[0], "enable:DisplayPort-4:10:1920:0");
    (void)r;
}

TEST(MutterConfig, SetModeConfigKeepsLayout) {
    DcState s = edp_only_state();
    DcLogical lm;
    lm.x = 1920;
    lm.connectors = {"DisplayPort-4"};
    s.logical.push_back(lm);
    s.monitors[1].modes[1].current = true;
    auto r = maya::build_set_mode_config(s, "DisplayPort-4", 1024, 768);
    ASSERT_TRUE(r.ok()) << r.error().message;
    ASSERT_EQ(r.value().size(), 2u);
    EXPECT_EQ(r.value()[0].monitors[0].second, "1920x1080@144.001");
    EXPECT_EQ(r.value()[1].x, 1920);
    EXPECT_EQ(r.value()[1].monitors[0].second, "1024x768@60.000");
    EXPECT_EQ(maya::build_set_mode_config(s, "DisplayPort-4", 5, 5).error().code, ENOENT);
    EXPECT_FALSE(maya::build_set_mode_config(edp_only_state(), "DisplayPort-4", 1024, 768).ok());
}

TEST_F(VirtualOutputDc, FailedEnableRollsTheOutputBack) {
    auto vo = make_dc(30ms);
    ASSERT_TRUE(vo.ok());
    dc->dp_listed = false; // Mutter never lists it
    auto r = vo.value().enable();
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ETIMEDOUT);
    EXPECT_EQ(trim(read_file(status)).substr(0, 3), "off") << "output left on after failed enable";
}

TEST_F(VirtualOutputDc, RollbackDisableWaitsMinimumEnabledTimeEvenWhenNotActive) {
    auto vo = make_dc(20ms, 0ms, 150ms);
    ASSERT_TRUE(vo.ok());
    dc->dp_listed = false; // enable fails after the connect timeout; the CRTC never became active
    uint64_t t0 = maya::now_us();
    EXPECT_FALSE(vo.value().enable().ok());
    EXPECT_GE(maya::now_us() - t0, 140'000u) << "rollback must respect the touch stamp";
    EXPECT_EQ(trim(read_file(status)).substr(0, 3), "off");
}

namespace {
bool applies_dp(const std::vector<DcApplyLogical> &l) {
    for (const auto &lm : l)
        for (const auto &mm : lm.monitors)
            if (mm.first == "DisplayPort-4")
                return true;
    return false;
}
} // namespace

TEST_F(VirtualOutputDc, DisableRemovesMutterMonitorEvenWithInactiveCrtc) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    write_file(status, "on");
    st.connected = true; // Mutter holds the logical monitor, the CRTC is off
    mutter_has_dp(*dc);
    ASSERT_TRUE(vo.value().disable().ok());
    ASSERT_EQ(dc->applied.size(), 1u);
    EXPECT_FALSE(applies_dp(dc->applied[0]));
    ASSERT_EQ(dc->status_at_apply.size(), 1u);
    EXPECT_EQ(dc->status_at_apply[0].substr(0, 2), "on") << "Mutter must go before sysfs off";
    EXPECT_EQ(trim(read_file(status)).substr(0, 3), "off");
    EXPECT_TRUE(st.log.empty());
}

TEST_F(VirtualOutputDc, RollbackRemovesTheMonitorMutterAcceptedBeforeSysfsOff) {
    auto vo = make_dc();
    ASSERT_TRUE(vo.ok());
    dc->track_logical = true;
    dc->rs = &st;
    dc->apply_does_not_activate = true; // ApplyMonitorsConfig succeeds, no CRTC ever
    ASSERT_FALSE(vo.value().enable().ok());
    ASSERT_EQ(dc->applied.size(), 2u);
    EXPECT_TRUE(applies_dp(dc->applied[0]));
    EXPECT_FALSE(applies_dp(dc->applied[1]));
    EXPECT_EQ(dc->status_at_apply[1].substr(0, 2), "on");
    EXPECT_EQ(trim(read_file(status)).substr(0, 3), "off");
}

TEST_F(VirtualOutput, DisableSeesACrtcThatBecameActiveDuringTheWait) {
    auto vo = make();
    ASSERT_TRUE(vo.ok());
    write_file(status, "on");
    st.connected = true;
    st.active_on_current_call = st.current_calls + 2; // inactive at the first read
    ASSERT_TRUE(vo.value().disable().ok());
    ASSERT_EQ(st.log.size(), 1u);
    EXPECT_EQ(st.log[0], "disable:DisplayPort-4");
    EXPECT_EQ(st.status_at_disable.substr(0, 2), "on");
}
