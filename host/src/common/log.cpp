#include "log.hpp"

#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace maya {

namespace {
std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
std::atomic<int> g_fd{2};
constexpr std::size_t kBufSize = 1024;

const char *level_name(LogLevel l) {
    switch (l) {
    case LogLevel::Trace:
        return "TRACE";
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warn:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    }
    return "?";
}

bool iequals(std::string_view a, const char *b) {
    std::size_t n = std::strlen(b);
    if (a.size() != n)
        return false;
    for (std::size_t i = 0; i < n; ++i) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        if (c != b[i])
            return false;
    }
    return true;
}
} // namespace

void set_log_level(LogLevel level) { g_level.store(static_cast<int>(level)); }
LogLevel log_level() { return static_cast<LogLevel>(g_level.load(std::memory_order_relaxed)); }
void set_log_fd(int fd) { g_fd.store(fd); }

bool parse_log_level(std::string_view s, LogLevel &out) {
    static const struct {
        const char *n;
        LogLevel l;
    } tbl[] = {{"trace", LogLevel::Trace},
               {"debug", LogLevel::Debug},
               {"info", LogLevel::Info},
               {"warn", LogLevel::Warn},
               {"error", LogLevel::Error}};
    for (auto &e : tbl) {
        if (iequals(s, e.n)) {
            out = e.l;
            return true;
        }
    }
    return false;
}

void log_write(LogLevel level, const char *module, const char *fmt, ...) {
    thread_local char buf[kBufSize];

    timespec ts;
    ::clock_gettime(CLOCK_REALTIME, &ts);
    tm tmv;
    ::localtime_r(&ts.tv_sec, &tmv);

    int n = std::snprintf(buf, kBufSize,
                          "%04d-%02d-%02dT%02d:%02d:%02d.%03d %s %s: ", tmv.tm_year + 1900,
                          tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                          static_cast<int>(ts.tv_nsec / 1000000), level_name(level), module);
    std::size_t len = n < 0 ? 0 : static_cast<std::size_t>(n);
    if (len >= kBufSize)
        len = kBufSize - 1;

    va_list ap;
    va_start(ap, fmt);
    int m = std::vsnprintf(buf + len, kBufSize - len, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    len += static_cast<std::size_t>(m);

    // Room for the trailing newline must remain; on truncation append "...".
    if (len > kBufSize - 2) {
        len = kBufSize - 2;
        std::memcpy(buf + len - 3, "...", 3);
    }
    buf[len++] = '\n';

    ssize_t r = ::write(g_fd.load(std::memory_order_relaxed), buf, len);
    (void)r;
}

} // namespace maya
