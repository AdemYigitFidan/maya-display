#include <gtest/gtest.h>

#include <cstdlib>
#include <stdlib.h>

#include <filesystem>
#include <fstream>

#include "link_detect.hpp"

using namespace maya;
namespace fs = std::filesystem;

namespace {
class FakeSysfs {
  public:
    FakeSysfs() {
        char tmpl[] = "/tmp/maya_sysfs_XXXXXX";
        if (!::mkdtemp(tmpl))
            std::abort();
        root_ = tmpl;
    }
    ~FakeSysfs() { fs::remove_all(root_); }
    void put(const std::string &dev, const std::string &file, const std::string &content) {
        fs::create_directories(fs::path(root_) / dev);
        std::ofstream(fs::path(root_) / dev / file) << content;
    }
    const std::string &root() const { return root_; }

  private:
    std::string root_;
};
AdbDevice dev(const std::string &usb, const std::string &serial = "SER1") {
    AdbDevice d;
    d.serial = serial;
    d.state = "device";
    d.usb = usb;
    return d;
}
} // namespace

TEST(LinkDetect, Usb2) {
    FakeSysfs fs_;
    fs_.put("1-2", "speed", "480\n");
    auto li = detect_link(fs_.root(), dev("1-2"));
    EXPECT_EQ(li.link, LinkClass::Usb2);
    EXPECT_EQ(li.speed_mbps, 480);
    EXPECT_TRUE(li.known);
}

TEST(LinkDetect, Usb3Speeds) {
    FakeSysfs fs_;
    fs_.put("1-2", "speed", "5000");
    fs_.put("1-3", "speed", "10000");
    EXPECT_EQ(detect_link(fs_.root(), dev("1-2")).link, LinkClass::Usb3);
    auto li = detect_link(fs_.root(), dev("1-3"));
    EXPECT_EQ(li.link, LinkClass::Usb3);
    EXPECT_EQ(li.speed_mbps, 10000);
}

TEST(LinkDetect, FullSpeedIsUsb2) {
    FakeSysfs fs_;
    fs_.put("1-2", "speed", "12\n");
    auto li = detect_link(fs_.root(), dev("1-2"));
    EXPECT_EQ(li.link, LinkClass::Usb2);
    EXPECT_EQ(li.speed_mbps, 12);
    EXPECT_TRUE(li.known);
}

TEST(LinkDetect, GarbageOrZeroSpeedIsUnknown) {
    for (const char *speed : {"", "0\n", "fast\n", "-480\n", "9999999999\n"}) {
        FakeSysfs fs_;
        fs_.put("1-2", "speed", speed);
        const auto li = detect_link(fs_.root(), dev("1-2"));
        EXPECT_FALSE(li.known) << speed;
        EXPECT_EQ(li.link, LinkClass::Usb2) << speed;
        EXPECT_EQ(li.speed_mbps, 0) << speed;
    }
}

TEST(LinkDetect, MissingSpeedUnknown) {
    FakeSysfs fs_;
    auto li = detect_link(fs_.root(), dev("1-2"));
    EXPECT_EQ(li.link, LinkClass::Usb2);
    EXPECT_EQ(li.speed_mbps, 0);
    EXPECT_FALSE(li.known);
}

TEST(LinkDetect, SerialScanFallback) {
    FakeSysfs fs_;
    fs_.put("3-1", "serial", "OTHER\n");
    fs_.put("3-1", "speed", "480\n");
    fs_.put("5-1", "serial", "SER1\n");
    fs_.put("5-1", "speed", "5000\n");
    auto li = detect_link(fs_.root(), dev("", "SER1"));
    EXPECT_EQ(li.link, LinkClass::Usb3);
    EXPECT_EQ(li.speed_mbps, 5000);
    EXPECT_TRUE(li.known);
}

TEST(LinkDetect, SerialScanNoMatch) {
    FakeSysfs fs_;
    fs_.put("3-1", "serial", "OTHER\n");
    fs_.put("3-1", "speed", "5000\n");
    EXPECT_FALSE(detect_link(fs_.root(), dev("", "SER1")).known);
}

TEST(LinkDetect, RejectsPathTraversalInUsb) {
    FakeSysfs fs_;
    fs_.put("1-2", "speed", "5000");
    EXPECT_FALSE(detect_link(fs_.root(), dev("../1-2")).known);
}

TEST(LinkDetect, MissingDirIsUnknown) {
    EXPECT_FALSE(detect_link("/nonexistent/maya_sysfs", dev("1-2")).known);
}

TEST(SelectDevice, SkipsUnauthorized) {
    AdbDevice a = dev("1-1", "A");
    a.state = "unauthorized";
    AdbDevice b = dev("1-2", "B");
    std::string hint;
    auto d = select_device({a, b}, &hint);
    ASSERT_TRUE(d.has_value());
    EXPECT_EQ(d->serial, "B");
}

TEST(SelectDevice, OnlyUnauthorized) {
    AdbDevice a = dev("1-1", "A");
    a.state = "unauthorized";
    std::string hint;
    EXPECT_FALSE(select_device({a}, &hint).has_value());
    EXPECT_NE(hint.find("unauthorized"), std::string::npos);
    EXPECT_NE(hint.find("Allow USB debugging"), std::string::npos);
}

TEST(SelectDevice, Empty) {
    std::string hint;
    EXPECT_FALSE(select_device({}, &hint).has_value());
    EXPECT_NE(hint.find("no device"), std::string::npos);
}

TEST(SelectDevice, NullHintOk) { EXPECT_FALSE(select_device({}, nullptr).has_value()); }
