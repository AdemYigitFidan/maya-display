#include "cli.hpp"

#include <cerrno>
#include <string_view>

namespace maya {

Result<CliOptions> parse_cli(int argc, const char *const *argv) {
    CliOptions o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        auto value = [&](std::string &out) -> bool {
            if (i + 1 >= argc)
                return false;
            out = argv[++i];
            return true;
        };
        if (a == "--foreground") {
            o.foreground = true;
        } else if (a == "--no-adb") {
            o.no_adb = true;
        } else if (a == "--help" || a == "-h") {
            o.help = true;
        } else if (a == "--version") {
            o.version = true;
        } else if (a == "--config") {
            if (!value(o.config_path))
                return Err(EINVAL, "--config needs a value");
        } else if (a == "--connector") {
            if (!value(o.connector))
                return Err(EINVAL, "--connector needs a value");
        } else if (a == "--log-level") {
            std::string v;
            if (!value(v))
                return Err(EINVAL, "--log-level needs a value");
            if (v == "trace")
                o.log_level = LogLevel::Trace;
            else if (v == "debug")
                o.log_level = LogLevel::Debug;
            else if (v == "info")
                o.log_level = LogLevel::Info;
            else if (v == "warn")
                o.log_level = LogLevel::Warn;
            else if (v == "error")
                o.log_level = LogLevel::Error;
            else
                return Err(EINVAL, "invalid --log-level '" + v + "' (trace|debug|info|warn|error)");
        } else if (a == "--link") {
            std::string v;
            if (!value(v))
                return Err(EINVAL, "--link needs a value");
            if (v == "usb2")
                o.link = LinkClass::Usb2;
            else if (v == "usb3")
                o.link = LinkClass::Usb3;
            else
                return Err(EINVAL, "invalid --link '" + v + "' (usb2|usb3)");
        } else {
            return Err(EINVAL, "unknown option '" + std::string(a) + "'");
        }
    }
    if (!o.foreground && !o.help && !o.version)
        return Err(EINVAL, "--foreground is required (daemon mode arrives in S11)");
    return o;
}

} // namespace maya
