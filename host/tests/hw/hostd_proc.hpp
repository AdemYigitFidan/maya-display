#pragma once
// Subprocess helpers for the hw tests that run maya-hostd and maya-testrecv as real processes
// (HostdLocal10Min, Backpressure). No shell is ever involved: posix_spawn with an explicit argv.
// Every child is killed and reaped by the RAII Child guard on every exit path (a failed ASSERT
// must never leave hostd running with the virtual output ON).
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern char **environ;

namespace maya::hw {

#ifndef MAYA_HOSTD_PATH
#define MAYA_HOSTD_PATH "maya-hostd"
#endif
#ifndef MAYA_TESTRECV_PATH
#define MAYA_TESTRECV_PATH "maya-testrecv"
#endif

// One child process; stdout and stderr go to `log_path`.
class Child {
  public:
    Child() = default;
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;
    ~Child() { kill_and_reap(); }

    bool spawn(const std::string &exe, const std::vector<std::string> &args,
               const std::string &log_path) {
        std::vector<char *> argv;
        argv.push_back(const_cast<char *>(exe.c_str()));
        for (const auto &a : args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 1, log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
                                         0644);
        posix_spawn_file_actions_adddup2(&fa, 1, 2);
        pid_t p = 0;
        const int rc = ::posix_spawn(&p, exe.c_str(), &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        if (rc != 0) {
            std::fprintf(stderr, "posix_spawn(%s): %s\n", exe.c_str(), std::strerror(rc));
            return false;
        }
        pid_ = p;
        return true;
    }

    pid_t pid() const { return pid_; }
    bool running() { return pid_ > 0 && !poll_exit().has_value(); }
    void signal(int sig) const {
        if (pid_ > 0 && !reaped_)
            ::kill(pid_, sig);
    }

    // Exit status if the child already ended (128+sig when signalled); reaps it.
    std::optional<int> poll_exit() {
        if (reaped_)
            return status_;
        if (pid_ <= 0)
            return std::nullopt;
        int st = 0;
        const pid_t r = ::waitpid(pid_, &st, WNOHANG);
        if (r == pid_) {
            reaped_ = true;
            status_ = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
            return status_;
        }
        if (r < 0 && errno != EINTR) {
            reaped_ = true;
            status_ = -1;
            return status_;
        }
        return std::nullopt;
    }

    // Waits up to timeout_ms for the child to exit.
    std::optional<int> wait_exit(int timeout_ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            if (auto r = poll_exit())
                return r;
            if (std::chrono::steady_clock::now() >= end)
                return std::nullopt;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    void kill_and_reap() {
        if (pid_ <= 0 || reaped_)
            return;
        ::kill(pid_, SIGKILL);
        int st = 0;
        while (::waitpid(pid_, &st, 0) < 0 && errno == EINTR) {
        }
        reaped_ = true;
        status_ = 128 + SIGKILL;
    }

  private:
    pid_t pid_ = -1;
    bool reaped_ = false;
    int status_ = -1;
};

inline std::string read_file(const std::string &path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Value of " key=<digits>" (or "key=" at line start) in `line`; nullopt when absent.
inline std::optional<long long> kv_int(const std::string &line, const std::string &key) {
    const std::string needle = key + "=";
    size_t pos = 0;
    while ((pos = line.find(needle, pos)) != std::string::npos) {
        if (pos == 0 || line[pos - 1] == ' ' || line[pos - 1] == ':')
            return std::strtoll(line.c_str() + pos + needle.size(), nullptr, 10);
        pos += needle.size();
    }
    return std::nullopt;
}

// Last line of `text` that contains `marker`.
inline std::string last_line_with(const std::string &text, const std::string &marker) {
    std::string best;
    std::istringstream is(text);
    for (std::string l; std::getline(is, l);)
        if (l.find(marker) != std::string::npos)
            best = l;
    return best;
}

// Summary line of maya-hostd (Session::finish).
struct HostdSummary {
    bool found = false;
    long long frames = 0, bytes = 0, avg_write_us = 0, max_write_us = 0, rejected = 0,
              write_errors = 0;
    long long clock_offset_us = 0;
    std::string csv_path;
};
inline HostdSummary parse_hostd_summary(const std::string &log) {
    HostdSummary s;
    const std::string l = last_line_with(log, "summary: frames=");
    if (l.empty())
        return s;
    s.found = true;
    s.frames = kv_int(l, "frames").value_or(-1);
    s.bytes = kv_int(l, "bytes").value_or(-1);
    s.avg_write_us = kv_int(l, "avg_write_us").value_or(-1);
    s.max_write_us = kv_int(l, "max_write_us").value_or(-1);
    s.rejected = kv_int(l, "rejected").value_or(-1);
    s.write_errors = kv_int(l, "write_errors").value_or(-1);
    s.clock_offset_us = kv_int(l, "clock_offset_us").value_or(0);
    if (auto p = l.find("csv="); p != std::string::npos) {
        s.csv_path = l.substr(p + 4);
        while (!s.csv_path.empty() && (s.csv_path.back() == '\n' || s.csv_path.back() == '\r'))
            s.csv_path.pop_back();
        if (s.csv_path == "-")
            s.csv_path.clear();
    }
    return s;
}

// Output line of maya-testrecv.
struct RecvSummary {
    bool found = false;
    long long frames = -1, bytes = -1, seq_gaps = -1, bye = -1, p50 = -1, p99 = -1;
};
inline RecvSummary parse_recv_summary(const std::string &log) {
    RecvSummary s;
    const std::string l = last_line_with(log, "testrecv: frames=");
    if (l.empty())
        return s;
    s.found = true;
    s.frames = kv_int(l, "frames").value_or(-1);
    s.bytes = kv_int(l, "bytes").value_or(-1);
    s.seq_gaps = kv_int(l, "seq_gaps").value_or(-1);
    s.bye = kv_int(l, "bye").value_or(-1);
    s.p50 = kv_int(l, "latency_us_p50").value_or(-1);
    s.p99 = kv_int(l, "latency_us_p99").value_or(-1);
    return s;
}

struct CsvRow {
    long long seq = 0;
    long long latency_us = 0;
    long long t_us = 0; // t_recv_us when the CSV has that column
};

// Column `lat_col` / `seq_col` of a CSV with a header line. Rows that do not parse are skipped.
inline std::vector<CsvRow> read_csv(const std::string &path, const std::string &seq_name,
                                    const std::string &lat_name) {
    std::vector<CsvRow> rows;
    std::ifstream f(path);
    std::string line;
    if (!std::getline(f, line))
        return rows;
    auto split = [](const std::string &s) {
        std::vector<std::string> out;
        std::stringstream ss(s);
        for (std::string c; std::getline(ss, c, ',');)
            out.push_back(c);
        return out;
    };
    const auto hdr = split(line);
    size_t si = hdr.size(), li = hdr.size(), ti = hdr.size();
    for (size_t i = 0; i < hdr.size(); ++i) {
        if (hdr[i] == seq_name)
            si = i;
        if (hdr[i] == lat_name)
            li = i;
        if (hdr[i] == "t_recv_us")
            ti = i;
    }
    if (si == hdr.size() || li == hdr.size())
        return rows;
    while (std::getline(f, line)) {
        const auto c = split(line);
        if (c.size() <= std::max(si, li))
            continue;
        char *e1 = nullptr, *e2 = nullptr;
        const long long sq = std::strtoll(c[si].c_str(), &e1, 10);
        const long long lt = std::strtoll(c[li].c_str(), &e2, 10);
        if (e1 == c[si].c_str() || e2 == c[li].c_str())
            continue;
        const long long tv = ti < c.size() ? std::strtoll(c[ti].c_str(), nullptr, 10) : 0;
        rows.push_back({sq, lt, tv});
    }
    return rows;
}

inline long long percentile_ll(std::vector<long long> v, double p) {
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * static_cast<double>(v.size() - 1))];
}

inline std::vector<long long> latencies(const std::vector<CsvRow> &rows, size_t from, size_t to) {
    std::vector<long long> v;
    for (size_t i = from; i < to && i < rows.size(); ++i)
        v.push_back(rows[i].latency_us);
    return v;
}

// "health fds=N rss_kib=M" / "exit fds=N rss_kib=M" lines logged by hostd itself every 10 s
// (and at exit). Parsed from the hostd log: works under setcap, needs no /proc/<pid> access.
struct Health {
    long long fds = -1, rss_kib = -1;
    int t_idx = 0; // sample index (10 s apart)
};
inline std::vector<Health> parse_health(const std::string &log) {
    std::vector<Health> v;
    std::istringstream is(log);
    for (std::string l; std::getline(is, l);) {
        if (l.find(" health fds=") == std::string::npos)
            continue;
        Health h;
        h.fds = kv_int(l, "fds").value_or(-1);
        h.rss_kib = kv_int(l, "rss_kib").value_or(-1);
        h.t_idx = static_cast<int>(v.size());
        v.push_back(h);
    }
    return v;
}

// True when 127.0.0.1:port can be bound (nothing listens there).
inline bool port_free(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); // like hostd: ignore TIME_WAIT
    const bool ok = ::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
    ::close(fd);
    return ok;
}

// Each test has its own default base (soak 28183, backpressure 28283). MAYA_TEST_PORT_BASE
// overrides it and then `offset` keeps the tests apart.
inline uint16_t test_port_base(uint16_t dflt, uint16_t offset = 0) {
    const char *e = std::getenv("MAYA_TEST_PORT_BASE");
    if (e && *e) {
        const long v = std::strtol(e, nullptr, 10);
        if (v > 1024 && v < 64000)
            return static_cast<uint16_t>(v + offset);
    }
    return dflt;
}

inline std::string make_temp_dir(const std::string &tag) {
    std::string t =
        (std::filesystem::temp_directory_path() / ("maya_hw_" + tag + "_XXXXXX")).string();
    if (!::mkdtemp(t.data()))
        return {};
    return t;
}

// maya-hostd + maya-testrecv for one streaming segment, on non-default ports with a private
// config / stats dir. Artifacts stay in `dir` (small) so the controller can archive them.
struct HostdRun {
    Child hostd;
    Child recv;
    std::string dir, hostd_log, recv_log, lat_csv, stats_dir;
    uint16_t vport = 0, cport = 0;

    // Fails (with a message in `err`) when the ports are busy or a spawn fails.
    bool start(const std::string &tag, uint16_t video_port, uint16_t control_port,
               uint64_t throttle_bps, int rcvbuf, std::string &err) {
        vport = video_port;
        cport = control_port;
        if (!port_free(vport) || !port_free(cport)) {
            err = "ports " + std::to_string(vport) + "/" + std::to_string(cport) +
                  " are busy (stray maya-hostd?); set MAYA_TEST_PORT_BASE to move the test ports";
            return false;
        }
        dir = make_temp_dir(tag);
        if (dir.empty()) {
            err = "cannot create a temp dir";
            return false;
        }
        stats_dir = dir + "/stats";
        hostd_log = dir + "/hostd.log";
        recv_log = dir + "/recv.log";
        lat_csv = dir + "/lat.csv";
        const std::string cfg = dir + "/hostd.conf";
        {
            std::ofstream f(cfg);
            f << "connector = "
              << (std::getenv("MAYA_TEST_CONNECTOR") && *std::getenv("MAYA_TEST_CONNECTOR")
                      ? std::getenv("MAYA_TEST_CONNECTOR")
                      : "DP-5")
              << "\nvideo_port = " << vport << "\ncontrol_port = " << cport
              << "\nstats_dir = " << stats_dir << "\n";
            if (!f) {
                err = "cannot write " + cfg;
                return false;
            }
        }
        if (!hostd.spawn(MAYA_HOSTD_PATH, {"--foreground", "--no-adb", "--config", cfg},
                         hostd_log)) {
            err = "cannot spawn maya-hostd";
            return false;
        }
        std::vector<std::string> ra = {
            "--out",          "/dev/null",           "--lat-csv",
            lat_csv,          "--video-port",        std::to_string(vport),
            "--control-port", std::to_string(cport), "--connect-timeout-ms",
            "30000"};
        if (throttle_bps) {
            ra.push_back("--throttle-bps");
            ra.push_back(std::to_string(throttle_bps));
        }
        if (rcvbuf) {
            ra.push_back("--rcvbuf");
            ra.push_back(std::to_string(rcvbuf));
        }
        if (!recv.spawn(MAYA_TESTRECV_PATH, ra, recv_log)) {
            err = "cannot spawn maya-testrecv";
            return false;
        }
        return true;
    }

    // Blocks until hostd logs "streaming" (or a child dies / timeout). False on failure.
    bool wait_streaming(int timeout_ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < end) {
            if (read_file(hostd_log).find("streaming ") != std::string::npos)
                return true;
            if (!hostd.running() || !recv.running())
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

    // SIGTERM hostd, then collect both exit codes (nullopt = timed out, killed by the guard).
    struct Exits {
        std::optional<int> hostd, recv;
    };
    Exits shutdown(int timeout_ms = 20000) {
        hostd.signal(SIGTERM);
        Exits e;
        e.hostd = hostd.wait_exit(timeout_ms);
        e.recv = recv.wait_exit(timeout_ms);
        return e;
    }
};

// Output status via sysfs; "off" forces disconnected, so a clean teardown reads "disconnected".
inline std::string read_status(const std::string &status_path) {
    std::string s = read_file(status_path);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    return s;
}

} // namespace maya::hw
