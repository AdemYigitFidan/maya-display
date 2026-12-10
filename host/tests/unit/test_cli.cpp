#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cli.hpp"

using namespace maya;

namespace {
Result<CliOptions> parse(std::vector<const char *> args) {
    args.insert(args.begin(), "maya-hostd");
    return parse_cli(static_cast<int>(args.size()), args.data());
}
} // namespace

TEST(Cli, AllFields) {
    auto r = parse({"--foreground", "--no-adb", "--connector", "DP-5", "--log-level", "debug",
                    "--config", "/x"});
    ASSERT_TRUE(r.ok());
    const CliOptions &o = r.value();
    EXPECT_TRUE(o.foreground);
    EXPECT_TRUE(o.no_adb);
    EXPECT_EQ(o.connector, "DP-5");
    EXPECT_EQ(o.config_path, "/x");
    ASSERT_TRUE(o.log_level.has_value());
    EXPECT_EQ(*o.log_level, LogLevel::Debug);
    EXPECT_FALSE(o.link.has_value());
    EXPECT_FALSE(o.help);
    EXPECT_FALSE(o.version);
}

TEST(Cli, ForegroundRequired) {
    auto r = parse({"--no-adb"});
    ASSERT_FALSE(r.ok());
    EXPECT_NE(r.error().message.find("daemon mode arrives in S11"), std::string::npos);
}

TEST(Cli, UnknownFlag) { EXPECT_FALSE(parse({"--foreground", "--bogus"}).ok()); }

TEST(Cli, MissingValue) { EXPECT_FALSE(parse({"--foreground", "--connector"}).ok()); }

TEST(Cli, BadLogLevel) { EXPECT_FALSE(parse({"--foreground", "--log-level", "loud"}).ok()); }

TEST(Cli, Link) {
    EXPECT_FALSE(parse({"--foreground", "--link", "usb4"}).ok());
    auto r = parse({"--foreground", "--link", "usb3"});
    ASSERT_TRUE(r.ok());
    ASSERT_TRUE(r.value().link.has_value());
    EXPECT_EQ(*r.value().link, LinkClass::Usb3);
    auto r2 = parse({"--foreground", "--link", "usb2"});
    ASSERT_TRUE(r2.ok());
    EXPECT_EQ(*r2.value().link, LinkClass::Usb2);
}

TEST(Cli, HelpVersionNoForeground) {
    auto h = parse({"--help"});
    ASSERT_TRUE(h.ok());
    EXPECT_TRUE(h.value().help);
    auto v = parse({"--version"});
    ASSERT_TRUE(v.ok());
    EXPECT_TRUE(v.value().version);
}

TEST(Cli, HelpMentionsNoAdb) {
    const std::string h = cli_help_text();
    EXPECT_NE(h.find("--no-adb"), std::string::npos);
    for (const char *opt : {"--foreground", "--config", "--connector", "--log-level", "--link",
                            "--version", "--help"})
        EXPECT_NE(h.find(opt), std::string::npos) << opt;
}
