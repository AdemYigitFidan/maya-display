#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "cli.hpp"
#include "config.hpp"
#include "log.hpp"
#include "maya_proto.h"
#include "session.hpp"

#ifndef MAYA_VERSION
#define MAYA_VERSION "0.0.0"
#endif

namespace {

std::atomic<bool> g_stop{false};
int g_wake_fd = -1;

// Async-signal-safe: set the flag, poke the session's eventfd.
void on_signal(int) {
    const int saved_errno = errno;
    g_stop.store(true, std::memory_order_relaxed);
    if (g_wake_fd >= 0) {
        const uint64_t one = 1;
        ssize_t r = ::write(g_wake_fd, &one, sizeof one);
        (void)r;
    }
    errno = saved_errno;
}

void install_signal_handlers() {
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    ::signal(SIGPIPE, SIG_IGN); // socket errors are handled through return codes (MSG_NOSIGNAL too)
}

// Config file (explicit --config must exist; the default path is optional) + CLI overrides.
maya::Result<maya::Config> effective_config(const maya::CliOptions &cli) {
    using namespace maya;
    const bool explicit_path = !cli.config_path.empty();
    const std::string path = explicit_path ? cli.config_path : default_config_path();
    auto r = load_config(path);
    if (!r.ok()) {
        const auto code = static_cast<ConfigError>(r.error().code);
        if (code == ConfigError::FileNotFound && !explicit_path && !cli.connector.empty())
            r = parse_config("connector = " + cli.connector + "\n");
        else if (code == ConfigError::MissingRequired && !cli.connector.empty()) {
            std::ifstream f(path);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            r = parse_config(text + "\nconnector = " + cli.connector + "\n");
        }
    }
    if (!r.ok())
        return r;
    Config c = std::move(r).value();
    if (!cli.connector.empty())
        c.connector = cli.connector;
    if (cli.log_level)
        c.log_level = *cli.log_level;
    return c;
}

} // namespace

int main(int argc, char **argv) {
    using namespace maya;
    auto cli = parse_cli(argc, argv);
    if (!cli.ok()) {
        std::fprintf(stderr, "maya-hostd: %s\n\n%s", cli.error().message.c_str(),
                     cli_help_text().c_str());
        return 2;
    }
    if (cli.value().version) {
        std::printf("maya-hostd %s (maya-proto %u)\n", MAYA_VERSION, MAYA_PROTO_VERSION);
        return 0;
    }
    if (cli.value().help) {
        std::fputs(cli_help_text().c_str(), stdout);
        return 0;
    }

    auto cfg = effective_config(cli.value());
    if (!cfg.ok()) {
        std::fprintf(stderr, "maya-hostd: %s\n", cfg.error().message.c_str());
        return 2;
    }
    set_log_level(cfg.value().log_level);
    for (const auto &w : cfg.value().warnings)
        MAYA_LOG(LogLevel::Warn, "main", "config: %s", w.c_str());

    SessionOptions so;
    so.cfg = std::move(cfg).value();
    so.no_adb = cli.value().no_adb;
    so.link_override = cli.value().link;
    auto session = Session::create(std::move(so));
    if (!session.ok()) {
        MAYA_LOG(LogLevel::Error, "main", "cannot start: %s", session.error().message.c_str());
        return 1;
    }
    g_wake_fd = session.value()->wake_fd();
    install_signal_handlers();
    const int rc = session.value()->run(g_stop);
    g_wake_fd = -1; // the eventfd dies with the Session; the handler must not write to a stale fd
    return rc;
}
