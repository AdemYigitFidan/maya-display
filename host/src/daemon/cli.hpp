#pragma once
#include <optional>
#include <string>

#include "log.hpp"
#include "rate_controller.hpp"
#include "result.hpp"

namespace maya {

struct CliOptions {
    bool foreground = false;
    bool no_adb = false;
    std::string config_path;
    std::string connector;
    std::optional<LogLevel> log_level;
    std::optional<LinkClass> link;
    bool help = false;
    bool version = false;
};

// argv[0] is the program name. --help/--version do not require --foreground.
Result<CliOptions> parse_cli(int argc, const char *const *argv);

// Text printed by --help (every option, one per line).
std::string cli_help_text();

} // namespace maya
