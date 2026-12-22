#include "adb_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

extern char **environ;

namespace maya {

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kMaxPayload = 1 << 20;

int ms_left(Clock::time_point deadline) {
    auto d = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    return d.count() < 0 ? 0 : static_cast<int>(d.count());
}

// Waits for fd readability. Returns 1 readable, 0 timeout, -1 error. Slices the wait to 50 ms
// when a stop flag is given so it stays responsive.
int wait_readable(int fd, int timeout_ms, const std::atomic<bool> *stop) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (stop && stop->load(std::memory_order_relaxed))
            return 0;
        int slice = timeout_ms < 0 ? 50 : ms_left(deadline);
        if (stop || timeout_ms < 0)
            slice = std::min(slice, 50);
        pollfd p{fd, POLLIN, 0};
        int r = ::poll(&p, 1, slice);
        if (r > 0)
            return 1;
        if (r < 0 && errno != EINTR)
            return -1;
        if (timeout_ms >= 0 && ms_left(deadline) == 0)
            return 0;
    }
}

// Reads exactly n bytes. timeout_ms < 0 means no idle limit (stop flag still honoured).
// Error codes: ETIMEDOUT, ECONNRESET (EOF), ECANCELED (stop), errno otherwise.
Result<void> read_exact(int fd, void *buf, size_t n, int timeout_ms,
                        const std::atomic<bool> *stop = nullptr) {
    auto *p = static_cast<char *>(buf);
    size_t got = 0;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeout_ms, 0));
    while (got < n) {
        int w = wait_readable(fd, timeout_ms < 0 ? -1 : ms_left(deadline), stop);
        if (w < 0)
            return Err(errno, std::string("poll: ") + std::strerror(errno));
        if (w == 0) {
            if (stop && stop->load(std::memory_order_relaxed))
                return Err(ECANCELED, "cancelled");
            return Err(ETIMEDOUT, "adb read timed out");
        }
        ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r > 0) {
            got += static_cast<size_t>(r);
        } else if (r == 0) {
            return Err(ECONNRESET, "adb connection closed");
        } else if (errno != EINTR && errno != EAGAIN) {
            return Err(errno, std::string("recv: ") + std::strerror(errno));
        }
    }
    return Ok();
}

Result<void> write_all(int fd, std::string_view data, int timeout_ms) {
    size_t sent = 0;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (sent < data.size()) {
        pollfd p{fd, POLLOUT, 0};
        int r = ::poll(&p, 1, ms_left(deadline));
        if (r == 0)
            return Err(ETIMEDOUT, "adb write timed out");
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return Err(errno, std::string("poll: ") + std::strerror(errno));
        }
        ssize_t w = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (w > 0)
            sent += static_cast<size_t>(w);
        else if (w < 0 && errno != EINTR && errno != EAGAIN)
            return Err(errno, std::string("send: ") + std::strerror(errno));
    }
    return Ok();
}

bool parse_hex4(const char *s, size_t &out) {
    size_t v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = s[i];
        unsigned d;
        if (c >= '0' && c <= '9')
            d = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = static_cast<unsigned>(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F')
            d = static_cast<unsigned>(c - 'A') + 10;
        else
            return false;
        v = v * 16 + d;
    }
    out = v;
    return true;
}

// Reads a 4-hex length + payload.
Result<std::string> read_lenprefixed(int fd, int timeout_ms,
                                     const std::atomic<bool> *stop = nullptr) {
    char hdr[4];
    if (auto r = read_exact(fd, hdr, 4, timeout_ms, stop); !r.ok())
        return r.error();
    size_t len = 0;
    if (!parse_hex4(hdr, len))
        return Err(EPROTO, "adb: bad length prefix");
    std::string s(len, '\0');
    if (len > 0)
        if (auto r = read_exact(fd, s.data(), len, timeout_ms, stop); !r.ok())
            return r.error();
    return s;
}

// Reads the 4-byte status. OKAY -> Ok; FAIL -> Err carrying the server message.
Result<void> read_status(int fd, int timeout_ms) {
    char st[4];
    if (auto r = read_exact(fd, st, 4, timeout_ms); !r.ok())
        return r.error();
    if (std::memcmp(st, "OKAY", 4) == 0)
        return Ok();
    if (std::memcmp(st, "FAIL", 4) == 0) {
        auto msg = read_lenprefixed(fd, timeout_ms);
        if (!msg.ok())
            return Err(EPROTO, "adb: FAIL (unreadable message)");
        return Err(EPROTO, std::move(msg).value());
    }
    return Err(EPROTO, "adb: unexpected status reply");
}

Result<void> send_request(int fd, std::string_view payload, int timeout_ms) {
    const auto frame = adb_frame(payload);
    if (!frame)
        return Err(EMSGSIZE, "adb request too long (" + std::to_string(payload.size()) + " B)");
    if (auto r = write_all(fd, *frame, timeout_ms); !r.ok())
        return r;
    return read_status(fd, timeout_ms);
}

// A device may follow a reverse: request with a second status ("OKAY" / "FAIL" + message) and/or a
// length-prefixed resolved-port string; silence or EOF (<= 200 ms) is success.
Result<void> read_late_status(int fd, const char *fallback) {
    if (wait_readable(fd, 200, nullptr) != 1)
        return Ok();
    char st[4];
    if (!read_exact(fd, st, 4, 200).ok() || std::memcmp(st, "FAIL", 4) != 0)
        return Ok();
    auto msg = read_lenprefixed(fd, 200);
    return Err(EPROTO, msg.ok() ? std::move(msg).value() : std::string(fallback));
}

Result<UniqueFd> connect_tcp(const std::string &host, uint16_t port, int timeout_ms) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
        return Err(EINVAL, "adb: bad host address " + host);
    UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!fd)
        return Err(errno, std::string("socket: ") + std::strerror(errno));
    int one = 1;
    ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (::connect(fd.get(), reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
        if (errno != EINPROGRESS)
            return Err(errno, std::string("connect: ") + std::strerror(errno));
        pollfd p{fd.get(), POLLOUT, 0};
        int r;
        do {
            r = ::poll(&p, 1, timeout_ms);
        } while (r < 0 && errno == EINTR);
        if (r == 0)
            return Err(ETIMEDOUT, "adb connect timed out");
        if (r < 0)
            return Err(errno, std::string("poll: ") + std::strerror(errno));
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        ::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soerr, &sl);
        if (soerr != 0)
            return Err(soerr, std::string("connect: ") + std::strerror(soerr));
    }
    return fd;
}

} // namespace

std::optional<std::string> adb_frame(std::string_view payload) {
    if (payload.size() > 0xffff)
        return std::nullopt;
    char hdr[8];
    std::snprintf(hdr, sizeof hdr, "%04x", static_cast<unsigned>(payload.size()));
    std::string out(hdr, 4);
    out.append(payload);
    return out;
}

std::vector<AdbDevice> adb_parse_devices(std::string_view text) {
    std::vector<AdbDevice> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        std::string_view line =
            text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        pos = nl == std::string_view::npos ? text.size() : nl + 1;
        std::vector<std::string_view> tok;
        size_t i = 0;
        while (i < line.size()) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r'))
                ++i;
            size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r')
                ++j;
            if (j > i)
                tok.push_back(line.substr(i, j - i));
            i = j;
        }
        if (tok.size() < 2)
            continue;
        AdbDevice d;
        d.serial = std::string(tok[0]);
        d.state = std::string(tok[1]);
        for (size_t k = 2; k < tok.size(); ++k) {
            size_t c = tok[k].find(':');
            if (c == std::string_view::npos)
                continue;
            std::string_view key = tok[k].substr(0, c), val = tok[k].substr(c + 1);
            if (key == "usb")
                d.usb = std::string(val);
            else if (key == "product")
                d.product = std::string(val);
            else if (key == "model")
                d.model = std::string(val);
        }
        out.push_back(std::move(d));
    }
    return out;
}

AdbClient::AdbClient(AdbOptions opts) : opts_(std::move(opts)) {}

Result<UniqueFd> AdbClient::connect_server() {
    return connect_tcp(opts_.host, opts_.port, opts_.io_timeout_ms);
}

Result<UniqueFd> AdbClient::connect_transport(const std::string &serial) {
    auto fd = connect_server();
    if (!fd.ok())
        return fd.error();
    if (auto r = send_request(fd.value().get(), "host:transport:" + serial, opts_.io_timeout_ms);
        !r.ok())
        return r.error();
    return fd;
}

Result<void> AdbClient::ensure_server() {
    if (connect_server().ok())
        return Ok();
    if (opts_.adb_path.empty())
        return Err(ECONNREFUSED, "adb server unreachable and adb_path not set");

    const char *argv[] = {opts_.adb_path.c_str(), "start-server", nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    // The child must not inherit our signal mask or ignored signals (the daemon ignores SIGPIPE
    // and routes SIGINT/SIGTERM): empty mask, default handlers.
    posix_spawnattr_t attr;
    if (int ar = posix_spawnattr_init(&attr); ar != 0) {
        posix_spawn_file_actions_destroy(&fa);
        return Err(ar, std::string("posix_spawnattr_init: ") + std::strerror(ar));
    }
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    int rc = posix_spawnattr_setsigmask(&attr, &none);
    if (rc == 0)
        rc = posix_spawnattr_setsigdefault(&attr, &defaults);
    if (rc == 0)
        rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    pid_t pid = -1;
    if (rc == 0)
        rc = ::posix_spawn(&pid, opts_.adb_path.c_str(), &fa, &attr,
                           const_cast<char *const *>(argv), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return Err(rc, "posix_spawn " + opts_.adb_path + ": " + std::strerror(rc));

    // `adb start-server` daemonizes and returns; bound the wait anyway.
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    for (;;) {
        int status = 0;
        pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid || (w < 0 && errno != EINTR))
            break;
        if (Clock::now() >= deadline) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    for (int i = 0; i < 20; ++i) {
        if (connect_server().ok())
            return Ok();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return Err(ECONNREFUSED, "adb server unreachable after start-server");
}

Result<std::string> AdbClient::version() {
    auto fd = connect_server();
    if (!fd.ok())
        return fd.error();
    if (auto r = send_request(fd.value().get(), "host:version", opts_.io_timeout_ms); !r.ok())
        return r.error();
    return read_lenprefixed(fd.value().get(), opts_.io_timeout_ms);
}

Result<std::vector<AdbDevice>> AdbClient::devices() {
    auto fd = connect_server();
    if (!fd.ok())
        return fd.error();
    if (auto r = send_request(fd.value().get(), "host:devices-l", opts_.io_timeout_ms); !r.ok())
        return r.error();
    auto txt = read_lenprefixed(fd.value().get(), opts_.io_timeout_ms);
    if (!txt.ok())
        return txt.error();
    return adb_parse_devices(txt.value());
}

Result<void> AdbClient::reverse_add(const std::string &serial, const std::string &remote,
                                    const std::string &local) {
    auto fd = connect_transport(serial);
    if (!fd.ok())
        return fd.error();
    const int f = fd.value().get();
    if (auto r = send_request(f, "reverse:forward:" + remote + ";" + local, opts_.io_timeout_ms);
        !r.ok())
        return r;
    return read_late_status(f, "adb: reverse forward failed");
}

Result<std::string> AdbClient::reverse_list(const std::string &serial) {
    auto fd = connect_transport(serial);
    if (!fd.ok())
        return fd.error();
    if (auto r = send_request(fd.value().get(), "reverse:list-forward", opts_.io_timeout_ms);
        !r.ok())
        return r.error();
    return read_lenprefixed(fd.value().get(), opts_.io_timeout_ms);
}

Result<void> AdbClient::reverse_remove_all(const std::string &serial) {
    auto fd = connect_transport(serial);
    if (!fd.ok())
        return fd.error();
    const int f = fd.value().get();
    if (auto r = send_request(f, "reverse:killforward-all", opts_.io_timeout_ms); !r.ok())
        return r;
    return read_late_status(f, "adb: killforward-all failed");
}

Result<std::string> AdbClient::shell(const std::string &serial, const std::string &cmd) {
    auto fd = connect_transport(serial);
    if (!fd.ok())
        return fd.error();
    const int f = fd.value().get();
    if (auto r = send_request(f, "shell:" + cmd, opts_.io_timeout_ms); !r.ok())
        return r.error();
    std::string out;
    char buf[4096];
    for (;;) {
        int w = wait_readable(f, opts_.io_timeout_ms, nullptr);
        if (w < 0)
            return Err(errno, std::string("poll: ") + std::strerror(errno));
        if (w == 0)
            return Err(ETIMEDOUT, "adb shell timed out");
        ssize_t r = ::recv(f, buf, sizeof buf, 0);
        if (r > 0) {
            out.append(buf, static_cast<size_t>(r));
            if (out.size() > kMaxPayload)
                return Err(EMSGSIZE, "adb shell output too large");
        } else if (r == 0) {
            return out;
        } else if (errno != EINTR && errno != EAGAIN) {
            return Err(errno, std::string("recv: ") + std::strerror(errno));
        }
    }
}

Result<void> AdbClient::track_devices(const std::function<void(std::vector<AdbDevice>)> &on_update,
                                      const std::atomic<bool> &stop) {
    auto fd = connect_server();
    if (!fd.ok())
        return fd.error();
    const int f = fd.value().get();
    if (auto r = send_request(f, "host:track-devices", opts_.io_timeout_ms); !r.ok())
        return r;
    while (!stop.load(std::memory_order_relaxed)) {
        auto snap = read_lenprefixed(f, -1, &stop);
        if (!snap.ok()) {
            if (snap.error().code == ECANCELED)
                return Ok();
            return snap.error();
        }
        on_update(adb_parse_devices(snap.value()));
    }
    return Ok();
}

} // namespace maya
