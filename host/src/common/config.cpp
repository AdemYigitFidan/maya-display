#include "config.hpp"

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <string>

#include "unique_fd.hpp"

namespace maya {

namespace {

std::string home_dir() {
    const char *h = ::getenv("HOME");
    return h ? h : "";
}

std::string_view trim(std::string_view s) {
    constexpr const char *ws = " \t\r";
    auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos)
        return {};
    auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

Error line_err(ConfigError code, std::size_t line, const std::string &msg) {
    return Err(static_cast<int>(code), "line " + std::to_string(line) + ": " + msg);
}

bool parse_bool(std::string_view v, bool &out) {
    if (v == "true" || v == "1" || v == "yes") {
        out = true;
        return true;
    }
    if (v == "false" || v == "0" || v == "no") {
        out = false;
        return true;
    }
    return false;
}

bool parse_port(std::string_view v, uint16_t &out) {
    unsigned p = 0;
    auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), p);
    if (v.empty() || ec != std::errc() || ptr != v.data() + v.size() || p < 1 || p > 65535)
        return false;
    out = static_cast<uint16_t>(p);
    return true;
}

} // namespace

std::string expand_home(std::string_view path) {
    if (path == "~")
        return home_dir();
    if (path.size() >= 2 && path[0] == '~' && path[1] == '/')
        return home_dir() + std::string(path.substr(1));
    return std::string(path);
}

std::string default_config_path() {
    const char *x = ::getenv("XDG_CONFIG_HOME");
    std::string base = (x && *x) ? std::string(x) : home_dir() + "/.config";
    return base + "/maya/hostd.conf";
}

Result<Config> parse_config(std::string_view text) {
    Config c;
    c.adb_path = home_dir() + "/Android/Sdk/platform-tools/adb";
    c.stats_dir = home_dir() + "/.local/state/maya";

    std::size_t lineno = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::string_view line =
            text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        ++lineno;

        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        // Inline comment: " #" (whitespace then hash).
        for (std::size_t i = 1; i < line.size(); ++i) {
            if (line[i] == '#' && (line[i - 1] == ' ' || line[i - 1] == '\t')) {
                line = trim(line.substr(0, i));
                break;
            }
        }

        auto eq = line.find('=');
        if (eq == std::string_view::npos)
            return line_err(ConfigError::Syntax, lineno, "expected 'key = value'");
        std::string_view key = trim(line.substr(0, eq));
        std::string_view val = trim(line.substr(eq + 1));
        if (key.empty())
            return line_err(ConfigError::Syntax, lineno, "empty key");

        auto bad = [&](const char *what) {
            return line_err(ConfigError::BadValue, lineno,
                            std::string("invalid ") + what + " '" + std::string(val) + "'");
        };

        if (key == "connector") {
            c.connector = std::string(val);
        } else if (key == "video_port") {
            if (!parse_port(val, c.video_port))
                return bad("video_port (1-65535)");
        } else if (key == "control_port") {
            if (!parse_port(val, c.control_port))
                return bad("control_port (1-65535)");
        } else if (key == "adb_path") {
            c.adb_path = expand_home(val);
        } else if (key == "log_level") {
            if (!parse_log_level(val, c.log_level))
                return bad("log_level");
        } else if (key == "lock_edp_60hz") {
            if (!parse_bool(val, c.lock_edp_60hz))
                return bad("boolean for lock_edp_60hz");
        } else if (key == "stats_dir") {
            c.stats_dir = expand_home(val);
        } else {
            c.warnings.push_back("line " + std::to_string(lineno) + ": unknown key '" +
                                 std::string(key) + "'");
        }
    }

    if (c.connector.empty())
        return Err(static_cast<int>(ConfigError::MissingRequired),
                   "missing required key 'connector'");
    return c;
}

Result<Config> load_config(const std::string &path) {
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        int e = errno;
        return Err(static_cast<int>(e == ENOENT || e == ENOTDIR ? ConfigError::FileNotFound
                                                                : ConfigError::ReadError),
                   "cannot open config '" + path + "': " + std::strerror(e));
    }
    std::string text;
    char buf[4096];
    for (;;) {
        ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return Err(static_cast<int>(ConfigError::ReadError),
                       "cannot read config '" + path + "': " + std::strerror(errno));
        }
        if (n == 0)
            break;
        text.append(buf, static_cast<std::size_t>(n));
    }
    auto r = parse_config(text);
    if (!r.ok())
        return Err(r.error().code, path + ": " + r.error().message);
    return r;
}

} // namespace maya
