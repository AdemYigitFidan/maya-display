#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

#include "adb_client.hpp"
#include "fake_adb_server.hpp"

using namespace maya;
using namespace maya::test;

namespace {
AdbOptions opts_for(const FakeAdbServer &s) {
    AdbOptions o;
    o.port = s.port();
    o.io_timeout_ms = 1000;
    return o;
}
constexpr const char *kSerial = "HA2A6G5W";
std::string fr(const std::string &p) { return FakeAdbServer::frame(p); }
} // namespace

TEST(FakeAdbServerTest, RecordsRequestsInOrder) {
    FakeAdbServer srv({{{"", "OKAY", false}, {"", "OKAY", false}}});
    AdbClient c(opts_for(srv));
    // Two requests on one connection via reverse_remove_all (transport + killforward-all).
    ASSERT_TRUE(c.reverse_remove_all(kSerial).ok());
    auto r = srv.requests();
    ASSERT_EQ(r.size(), 2u);
    EXPECT_EQ(r[0], "host:transport:HA2A6G5W");
    EXPECT_EQ(r[1], "reverse:killforward-all");
}

TEST(AdbFrame, PrefixesHexLength) { EXPECT_EQ(adb_frame("host:version"), "000chost:version"); }

TEST(AdbClient, VersionParsesPayload) {
    FakeAdbServer srv({{{"host:version", "OKAY00040029", false}}});
    AdbClient c(opts_for(srv));
    auto v = c.version();
    ASSERT_TRUE(v.ok());
    EXPECT_EQ(v.value(), "0029");
}

TEST(AdbClient, FailCarriesMessage) {
    FakeAdbServer srv({{{"", "FAIL0013device unauthorized", false}}});
    AdbClient c(opts_for(srv));
    auto v = c.version();
    ASSERT_FALSE(v.ok());
    EXPECT_EQ(v.error().message, "device unauthorized");
}

TEST(AdbClient, DevicesL_ParsesFields) {
    const std::string line = "HA2A6G5W              device usb:1-2 product:TB373FU "
                             "model:Lenovo_TB373FU device:TB373FU transport_id:3\n";
    FakeAdbServer srv({{{"host:devices-l", "OKAY" + fr(line), false}}});
    AdbClient c(opts_for(srv));
    auto d = c.devices();
    ASSERT_TRUE(d.ok());
    ASSERT_EQ(d.value().size(), 1u);
    EXPECT_EQ(d.value()[0].serial, "HA2A6G5W");
    EXPECT_EQ(d.value()[0].state, "device");
    EXPECT_EQ(d.value()[0].usb, "1-2");
    EXPECT_EQ(d.value()[0].product, "TB373FU");
    EXPECT_EQ(d.value()[0].model, "Lenovo_TB373FU");
}

TEST(AdbClient, DevicesL_RealLineVector) {
    auto d = adb_parse_devices("HA2A6G5W device usb:5-1 product:TB373FU_TR model:TB373FU "
                               "device:TB373FU transport_id:2\n");
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0].usb, "5-1");
    EXPECT_EQ(d[0].product, "TB373FU_TR");
    EXPECT_EQ(d[0].model, "TB373FU");
}

TEST(AdbClient, DevicesL_Unauthorized) {
    FakeAdbServer srv({{{"", "OKAY" + fr("XYZ unauthorized usb:1-2 transport_id:1\n"), false}},
                       {{"", "OKAY0000", false}}});
    AdbClient c(opts_for(srv));
    auto d = c.devices();
    ASSERT_TRUE(d.ok());
    ASSERT_EQ(d.value().size(), 1u);
    EXPECT_EQ(d.value()[0].state, "unauthorized");
    EXPECT_TRUE(d.value()[0].product.empty());
    EXPECT_TRUE(d.value()[0].model.empty());
    auto e = c.devices();
    ASSERT_TRUE(e.ok());
    EXPECT_TRUE(e.value().empty());
}

TEST(AdbClient, ReverseAddSendsTransportThenForward) {
    for (const char *second : {"OKAY", "OKAY0000"}) {
        FakeAdbServer srv({{{"", "OKAY", false}, {"", second, false}}});
        AdbClient c(opts_for(srv));
        auto r = c.reverse_add(kSerial, "tcp:27183", "tcp:27183");
        ASSERT_TRUE(r.ok()) << r.error().message;
        EXPECT_EQ(srv.requests(),
                  (std::vector<std::string>{"host:transport:HA2A6G5W",
                                            "reverse:forward:tcp:27183;tcp:27183"}));
    }
}

TEST(AdbClient, ReverseAddDeviceFailAfterOkay) {
    FakeAdbServer srv({{{"", "OKAY", false}, {"", "OKAYFAIL0007no port", false}}});
    AdbClient c(opts_for(srv));
    auto r = c.reverse_add(kSerial, "tcp:1", "tcp:1");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().message, "no port");
}

TEST(AdbClient, ReverseAddTransportFail) {
    FakeAdbServer srv({{{"", "FAIL001bdevice 'HA2A6G5W' not found", false}}});
    AdbClient c(opts_for(srv));
    auto r = c.reverse_add(kSerial, "tcp:27183", "tcp:27183");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().message, "device 'HA2A6G5W' not found");
}

TEST(AdbClient, ReverseRemoveAllRequest) {
    FakeAdbServer srv({{{"", "OKAY", false}, {"", "OKAY", false}}});
    AdbClient c(opts_for(srv));
    ASSERT_TRUE(c.reverse_remove_all(kSerial).ok());
    ASSERT_EQ(srv.requests().size(), 2u);
    EXPECT_EQ(srv.requests()[1], "reverse:killforward-all");
}

TEST(AdbClient, ReverseListReturnsText) {
    FakeAdbServer srv(
        {{{"", "OKAY", false},
          {"reverse:list-forward", "OKAY" + fr("(reverse) tcp:27183 tcp:27183\n"), false}}});
    AdbClient c(opts_for(srv));
    auto l = c.reverse_list(kSerial);
    ASSERT_TRUE(l.ok());
    EXPECT_EQ(l.value(), "(reverse) tcp:27183 tcp:27183\n");
}

TEST(AdbClient, ShellReadsUntilEof) {
    FakeAdbServer srv({{{"", "OKAY", false}, {"shell:echo hi", "OKAYhi\n", true}}});
    AdbClient c(opts_for(srv));
    auto s = c.shell(kSerial, "echo hi");
    ASSERT_TRUE(s.ok());
    EXPECT_EQ(s.value(), "hi\n");
}

TEST(AdbClient, DropMidReplyDoesNotHang) {
    FakeAdbServer srv({{{"", "OKAY00040029", false}}});
    srv.drop_after_bytes(6);
    AdbClient c(opts_for(srv));
    auto t0 = std::chrono::steady_clock::now();
    auto v = c.version();
    auto dt = std::chrono::steady_clock::now() - t0;
    EXPECT_FALSE(v.ok());
    EXPECT_LT(dt, std::chrono::milliseconds(2000));
}

TEST(AdbClient, ServerNotRunningFailsFast) {
    uint16_t dead;
    {
        FakeAdbServer srv;
        dead = srv.port();
    }
    AdbOptions o;
    o.port = dead;
    o.io_timeout_ms = 500;
    AdbClient c(o);
    EXPECT_FALSE(c.version().ok());
}

namespace {
struct TmpScript {
    std::string dir, script, marker;
    TmpScript() {
        char tmpl[] = "/tmp/maya_adb_testXXXXXX";
        dir = ::mkdtemp(tmpl);
        script = dir + "/fake_adb.sh";
        marker = dir + "/runs";
        std::ofstream(script) << "#!/bin/sh\necho \"$@\" >> '" << marker << "'\nexit 0\n";
        ::chmod(script.c_str(), 0755);
    }
    ~TmpScript() {
        ::unlink(script.c_str());
        ::unlink(marker.c_str());
        ::rmdir(dir.c_str());
    }
    int runs() const {
        std::ifstream f(marker);
        int n = 0;
        std::string l;
        while (std::getline(f, l))
            ++n;
        return n;
    }
};
} // namespace

TEST(AdbClient, EnsureServerSpawnsOnce) {
    TmpScript t;
    uint16_t dead;
    {
        FakeAdbServer srv;
        dead = srv.port();
    }
    AdbOptions o;
    o.port = dead;
    o.adb_path = t.script;
    o.io_timeout_ms = 300;
    AdbClient c(o);
    auto r = c.ensure_server();
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().message, "adb server unreachable after start-server");
    EXPECT_EQ(t.runs(), 1);
}

TEST(AdbClient, EnsureServerNoSpawnWhenUp) {
    TmpScript t;
    FakeAdbServer srv;
    AdbOptions o = opts_for(srv);
    o.adb_path = t.script;
    AdbClient c(o);
    EXPECT_TRUE(c.ensure_server().ok());
    EXPECT_EQ(t.runs(), 0);
}

TEST(AdbClient, TrackDevicesDeliversUpdates) {
    const std::string dev = "HA2A6G5W\tdevice\n";
    FakeAdbServer srv({{{"host:track-devices", "OKAY0000" + fr(dev), true}}});
    AdbClient c(opts_for(srv));
    std::vector<size_t> sizes;
    std::atomic<bool> stop{false};
    auto r = c.track_devices([&](std::vector<AdbDevice> d) { sizes.push_back(d.size()); }, stop);
    EXPECT_FALSE(r.ok()); // server closed the stream
    EXPECT_EQ(sizes, (std::vector<size_t>{0, 1}));
}

TEST(AdbClient, TrackDevicesStopReturnsQuickly) {
    FakeAdbServer srv({{{"host:track-devices", "OKAY0000", false}}});
    AdbClient c(opts_for(srv));
    std::atomic<bool> stop{false};
    std::atomic<int> n{0};
    std::thread t([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        stop = true;
    });
    auto t0 = std::chrono::steady_clock::now();
    auto r = c.track_devices([&](std::vector<AdbDevice>) { ++n; }, stop);
    auto dt = std::chrono::steady_clock::now() - t0;
    t.join();
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(n.load(), 1);
    EXPECT_LT(dt, std::chrono::milliseconds(150 + 200));
}
