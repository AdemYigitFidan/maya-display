#include <cerrno>
#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>

#include "drm_device.hpp"

namespace fs = std::filesystem;

class DrmDevice : public ::testing::Test {
  protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("maya_drm_test_" + std::to_string(::getpid()) + "_" +
                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root_);
        fs::create_directories(root_);
    }
    void TearDown() override { fs::remove_all(root_); }

    void add_card(const std::string &card, const std::string &vendor,
                  const std::string &connector = "") {
        fs::create_directories(root_ / card / "device");
        std::ofstream(root_ / card / "device" / "vendor") << vendor << "\n";
        std::ofstream(root_ / card / "version") << "1\n";
        if (!connector.empty())
            fs::create_directories(root_ / (card + "-" + connector));
    }
    std::string dir() const { return root_.string(); }

    fs::path root_;
};

TEST_F(DrmDevice, SelectsAmdCardWithConnector) {
    add_card("card0", "0x10de", "DP-5");
    add_card("card2", "0x1002", "DP-5");
    auto r = maya::select_amd_card(dir(), "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value(), "card2");
}

TEST_F(DrmDevice, SelectsAmdCardWithOtherNumber) {
    add_card("card0", "0x10de", "DP-5");
    add_card("card7", "0x1002", "DP-5");
    auto r = maya::select_amd_card(dir(), "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value(), "card7");
}

TEST_F(DrmDevice, SkipsAmdCardWithoutConnector) {
    add_card("card1", "0x1002");
    add_card("card3", "0x1002", "DP-5");
    auto r = maya::select_amd_card(dir(), "DP-5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value(), "card3");
}

TEST_F(DrmDevice, IgnoresConnectorEntriesAsCards) {
    fs::create_directories(root_ / "card2-DP-5" / "device");
    std::ofstream(root_ / "card2-DP-5" / "device" / "vendor") << "0x1002\n";
    auto r = maya::select_amd_card(dir(), "DP-5");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENODEV);
}

TEST_F(DrmDevice, NoAmdCardWithConnector) {
    add_card("card0", "0x10de", "DP-9");
    auto r = maya::select_amd_card(dir(), "DP-9");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENODEV);
    EXPECT_NE(r.error().message.find("DP-9"), std::string::npos);
}

TEST_F(DrmDevice, RenderNodeFound) {
    add_card("card2", "0x1002", "DP-5");
    fs::create_directories(root_ / "card2" / "device" / "drm" / "card2");
    fs::create_directories(root_ / "card2" / "device" / "drm" / "renderD128");
    auto r = maya::find_render_node_name(dir(), "card2");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value(), "renderD128");
}

TEST_F(DrmDevice, RenderNodeMissing) {
    add_card("card2", "0x1002", "DP-5");
    fs::create_directories(root_ / "card2" / "device" / "drm" / "card2");
    auto r = maya::find_render_node_name(dir(), "card2");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, ENOENT);
}
