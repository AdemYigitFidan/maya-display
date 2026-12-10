#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "clock.hpp"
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
    std::vector<std::pair<std::string, std::string>> props;
    std::string changed_name = "DisplayPort-4";
    int list_calls = 0;
};

struct FakeRandr : IRandr {
    explicit FakeRandr(FakeState &s) : s_(s) {}
    Result<std::vector<OutputInfo>> list_outputs() override {
        ++s_.list_calls;
        std::string st = trim(read_file(s_.status_path));
        if (st == "off") {
            s_.connected = false;
            s_.active = false;
        } else if (st == "on" && !s_.connected) {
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
        uint64_t t0 = maya::now_us();
        for (int i = 0; i < 5; ++i)
            w.post(ev);
        uint64_t dt = maya::now_us() - t0;
        EXPECT_LT(dt, 5000u) << "post() blocked for " << dt << " us";
    } // dtor waits for the in-flight refresh and joins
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
