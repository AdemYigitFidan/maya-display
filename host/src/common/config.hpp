#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "log.hpp"
#include "result.hpp"

namespace maya {

enum class ConfigError : int {
    FileNotFound = 1,
    ReadError = 2,
    Syntax = 3,
    BadValue = 4,
    MissingRequired = 5,
};

struct Config {
    std::string connector;
    uint16_t video_port = 27183;
    uint16_t control_port = 27184;
    std::string adb_path;
    LogLevel log_level = LogLevel::Info;
    bool lock_edp_60hz = false;
    std::string stats_dir;
    std::vector<std::string> warnings;
};

Result<Config> parse_config(std::string_view text);
Result<Config> load_config(const std::string &path);
std::string expand_home(std::string_view path);
std::string default_config_path();

} // namespace maya
