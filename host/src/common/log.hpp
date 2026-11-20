#pragma once
#include <string_view>

namespace maya {

enum class LogLevel { Trace, Debug, Info, Warn, Error };

void set_log_level(LogLevel level);
LogLevel log_level();
bool parse_log_level(std::string_view s, LogLevel &out);

// Formats "YYYY-MM-DDTHH:MM:SS.mmm LEVEL module: msg\n" into a thread-local 1 KiB buffer
// and emits it with a single write(2). No heap allocation on the formatting path;
// localtime_r may initialize tz data on first use.
void log_write(LogLevel level, const char *module, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

// Test hook: redirect log output (default: 2).
void set_log_fd(int fd);

} // namespace maya

#define MAYA_LOG(level, module, ...)                                                               \
    do {                                                                                           \
        if (static_cast<int>(level) >= static_cast<int>(::maya::log_level()))                      \
            ::maya::log_write((level), (module), __VA_ARGS__);                                     \
    } while (0)
