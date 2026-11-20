#include <gtest/gtest.h>
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "config.hpp"

using namespace maya;

namespace {
struct EnvGuard {
    std::string name;
    std::string old;
    bool had;
    EnvGuard(const char *n, const char *v) : name(n) {
        const char *o = ::getenv(n);
        had = o != nullptr;
        if (had)
            old = o;
        if (v)
            ::setenv(n, v, 1);
        else
            ::unsetenv(n);
    }
    ~EnvGuard() {
        if (had)
            ::setenv(name.c_str(), old.c_str(), 1);
        else
            ::unsetenv(name.c_str());
    }
};
} // namespace

TEST(Config, EmptyIsMissingRequired) {
    auto r = parse_config("");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::MissingRequired));
}

TEST(Config, OnlyCommentsIsMissingRequired) {
    auto r = parse_config("# nothing\n   \n# more\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::MissingRequired));
}

TEST(Config, MinimalWithDefaults) {
    EnvGuard h("HOME", "/home/test");
    auto r = parse_config("connector = DP-3\n");
    ASSERT_TRUE(r.ok()) << r.error().message;
    const Config &c = r.value();
    EXPECT_EQ(c.connector, "DP-3");
    EXPECT_EQ(c.video_port, 27183);
    EXPECT_EQ(c.control_port, 27184);
    EXPECT_EQ(c.log_level, LogLevel::Info);
    EXPECT_FALSE(c.lock_edp_60hz);
    EXPECT_EQ(c.adb_path, "/home/test/Android/Sdk/platform-tools/adb");
    EXPECT_EQ(c.stats_dir, "/home/test/.local/state/maya");
    EXPECT_TRUE(c.warnings.empty());
}

TEST(Config, CommentsAndWhitespace) {
    auto r = parse_config("# header\n"
                          "   connector   =   DP-2   \n"
                          "  # indented comment\n"
                          "video_port = 1234 # inline comment\n"
                          "\n");
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(r.value().connector, "DP-2");
    EXPECT_EQ(r.value().video_port, 1234);
}

TEST(Config, AllKeys) {
    auto r = parse_config("connector = DP-1\nvideo_port = 1\ncontrol_port = 65535\n"
                          "adb_path = /usr/bin/adb\nlog_level = debug\nlock_edp_60hz = yes\n"
                          "stats_dir = /tmp/s\n");
    ASSERT_TRUE(r.ok()) << r.error().message;
    const Config &c = r.value();
    EXPECT_EQ(c.video_port, 1);
    EXPECT_EQ(c.control_port, 65535);
    EXPECT_EQ(c.adb_path, "/usr/bin/adb");
    EXPECT_EQ(c.log_level, LogLevel::Debug);
    EXPECT_TRUE(c.lock_edp_60hz);
    EXPECT_EQ(c.stats_dir, "/tmp/s");
}

TEST(Config, UnknownKeyWarns) {
    auto r = parse_config("connector = DP-1\nfoo = bar\n");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.value().warnings.size(), 1u);
    EXPECT_NE(r.value().warnings[0].find("foo"), std::string::npos);
    EXPECT_NE(r.value().warnings[0].find("line 2"), std::string::npos);
}

TEST(Config, PortOutOfRange) {
    for (const char *v : {"0", "70000", "65536", "-1", "abc", ""}) {
        auto r = parse_config(std::string("connector = DP-1\nvideo_port = ") + v + "\n");
        ASSERT_FALSE(r.ok()) << v;
        EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::BadValue)) << v;
        EXPECT_NE(r.error().message.find("line 2"), std::string::npos) << r.error().message;
    }
}

TEST(Config, BoolVariants) {
    for (const char *t : {"true", "1", "yes"}) {
        auto r = parse_config(std::string("connector = a\nlock_edp_60hz = ") + t + "\n");
        ASSERT_TRUE(r.ok()) << t;
        EXPECT_TRUE(r.value().lock_edp_60hz) << t;
    }
    for (const char *f : {"false", "0", "no"}) {
        auto r = parse_config(std::string("connector = a\nlock_edp_60hz = ") + f + "\n");
        ASSERT_TRUE(r.ok()) << f;
        EXPECT_FALSE(r.value().lock_edp_60hz) << f;
    }
    auto r = parse_config("connector = a\nlock_edp_60hz = maybe\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::BadValue));
}

TEST(Config, BadLogLevel) {
    auto r = parse_config("connector = a\nlog_level = loud\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::BadValue));
}

TEST(Config, SyntaxErrorNoEquals) {
    auto r = parse_config("connector = a\njust some text\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::Syntax));
    EXPECT_NE(r.error().message.find("line 2"), std::string::npos);
}

TEST(Config, SyntaxErrorEmptyKey) {
    auto r = parse_config("= value\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::Syntax));
    EXPECT_NE(r.error().message.find("line 1"), std::string::npos);
}

TEST(Config, EmptyConnectorIsMissing) {
    auto r = parse_config("connector =\n");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::MissingRequired));
}

TEST(Config, HomeExpansion) {
    EnvGuard h("HOME", "/home/test");
    EXPECT_EQ(expand_home("~"), "/home/test");
    EXPECT_EQ(expand_home("~/x/y"), "/home/test/x/y");
    EXPECT_EQ(expand_home("/abs/~"), "/abs/~");
    EXPECT_EQ(expand_home("~other/x"), "~other/x");
    auto r = parse_config("connector = a\nadb_path = ~/bin/adb\nstats_dir = ~/st\n");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.value().adb_path, "/home/test/bin/adb");
    EXPECT_EQ(r.value().stats_dir, "/home/test/st");
}

TEST(Config, DefaultConfigPathXdg) {
    EnvGuard h("HOME", "/home/test");
    {
        EnvGuard x("XDG_CONFIG_HOME", "/xdg");
        EXPECT_EQ(default_config_path(), "/xdg/maya/hostd.conf");
    }
    {
        EnvGuard x("XDG_CONFIG_HOME", nullptr);
        EXPECT_EQ(default_config_path(), "/home/test/.config/maya/hostd.conf");
    }
    {
        EnvGuard x("XDG_CONFIG_HOME", "");
        EXPECT_EQ(default_config_path(), "/home/test/.config/maya/hostd.conf");
    }
}

TEST(Config, MissingFile) {
    auto r = load_config("/nonexistent/dir/hostd.conf");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::FileNotFound));
    EXPECT_NE(r.error().message.find("/nonexistent/dir/hostd.conf"), std::string::npos);
}

TEST(Config, ReadErrorOnDirectory) {
    auto r = load_config(::testing::TempDir());
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, static_cast<int>(ConfigError::ReadError));
}

TEST(Config, LoadFromFile) {
    auto path = std::filesystem::path(::testing::TempDir()) / "maya_test_hostd.conf";
    {
        std::ofstream f(path);
        f << "connector = DP-9\n";
    }
    auto r = load_config(path.string());
    std::filesystem::remove(path);
    ASSERT_TRUE(r.ok()) << r.error().message;
    EXPECT_EQ(r.value().connector, "DP-9");
}
