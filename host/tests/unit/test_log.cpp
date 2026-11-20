#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <regex>
#include <string>

#include "log.hpp"

using namespace maya;

namespace {
struct LogCapture {
    int rd = -1, wr = -1;
    LogLevel saved = log_level();
    LogCapture() {
        int p[2];
        EXPECT_EQ(::pipe(p), 0);
        rd = p[0];
        wr = p[1];
        set_log_fd(wr);
    }
    ~LogCapture() {
        set_log_fd(2);
        set_log_level(saved);
        ::close(rd);
        ::close(wr);
    }
    std::string drain() {
        std::string out;
        char buf[4096];
        // Writes are small enough to sit in the pipe; read what is available.
        ssize_t n = ::read(rd, buf, sizeof buf);
        if (n > 0)
            out.assign(buf, static_cast<std::size_t>(n));
        return out;
    }
};
} // namespace

TEST(Log, FormatMatches) {
    LogCapture cap;
    set_log_level(LogLevel::Trace);
    log_write(LogLevel::Info, "mod", "hello %d", 5);
    std::string s = cap.drain();
    std::regex re(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3} INFO mod: hello 5\n$)");
    EXPECT_TRUE(std::regex_match(s, re)) << s;
}

TEST(Log, LevelNames) {
    LogCapture cap;
    set_log_level(LogLevel::Trace);
    const struct {
        LogLevel l;
        const char *n;
    } cases[] = {{LogLevel::Trace, " TRACE "},
                 {LogLevel::Debug, " DEBUG "},
                 {LogLevel::Info, " INFO "},
                 {LogLevel::Warn, " WARN "},
                 {LogLevel::Error, " ERROR "}};
    for (auto &c : cases) {
        log_write(c.l, "m", "x");
        std::string s = cap.drain();
        EXPECT_NE(s.find(c.n), std::string::npos) << s;
    }
}

TEST(Log, MacroFiltersByLevel) {
    LogCapture cap;
    set_log_level(LogLevel::Warn);
    int evaluated = 0;
    auto side = [&] { return ++evaluated; };
    MAYA_LOG(LogLevel::Info, "m", "v=%d", side());
    EXPECT_EQ(evaluated, 0); // arguments not evaluated when filtered
    MAYA_LOG(LogLevel::Error, "m", "v=%d", side());
    EXPECT_EQ(evaluated, 1);
    std::string s = cap.drain();
    EXPECT_NE(s.find("ERROR m: v=1"), std::string::npos) << s;
    EXPECT_EQ(s.find("INFO"), std::string::npos);
}

TEST(Log, TruncatesLongMessage) {
    LogCapture cap;
    set_log_level(LogLevel::Info);
    std::string big(2000, 'a');
    log_write(LogLevel::Info, "m", "%s", big.c_str());
    std::string s = cap.drain();
    ASSERT_LE(s.size(), 1024u);
    ASSERT_GE(s.size(), 1000u);
    EXPECT_EQ(s.back(), '\n');
    EXPECT_EQ(s.substr(s.size() - 4), "...\n");
}

TEST(Log, SingleWritePerLine) {
    LogCapture cap;
    set_log_level(LogLevel::Info);
    log_write(LogLevel::Info, "m", "one");
    log_write(LogLevel::Info, "m", "two");
    std::string s = cap.drain();
    EXPECT_EQ(std::count(s.begin(), s.end(), '\n'), 2);
}

TEST(Log, ParseLevel) {
    LogLevel l = LogLevel::Info;
    EXPECT_TRUE(parse_log_level("debug", l));
    EXPECT_EQ(l, LogLevel::Debug);
    EXPECT_TRUE(parse_log_level("TRACE", l));
    EXPECT_EQ(l, LogLevel::Trace);
    EXPECT_TRUE(parse_log_level("warn", l));
    EXPECT_EQ(l, LogLevel::Warn);
    EXPECT_TRUE(parse_log_level("error", l));
    EXPECT_EQ(l, LogLevel::Error);
    EXPECT_TRUE(parse_log_level("info", l));
    EXPECT_EQ(l, LogLevel::Info);
    l = LogLevel::Warn;
    EXPECT_FALSE(parse_log_level("loud", l));
    EXPECT_EQ(l, LogLevel::Warn);
}

TEST(Log, SetGetLevel) {
    LogLevel saved = log_level();
    set_log_level(LogLevel::Debug);
    EXPECT_EQ(log_level(), LogLevel::Debug);
    set_log_level(saved);
}
