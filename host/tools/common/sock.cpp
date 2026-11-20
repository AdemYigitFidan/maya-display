#include "sock.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "clock.hpp"
#include "maya_proto_codec.hpp"

namespace maya::tools {

namespace {

std::string errno_str(const char *what) { return std::string(what) + ": " + std::strerror(errno); }

sockaddr_in loopback(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

// Waits for `events` on fd; returns >0 ready, 0 timeout, <0 error. Retries on EINTR.
int poll_one(int fd, short events, int timeout_ms) {
    const uint64_t deadline = now_us() + static_cast<uint64_t>(std::max(timeout_ms, 0)) * 1000u;
    for (;;) {
        uint64_t now = now_us();
        int left = now >= deadline ? 0 : static_cast<int>((deadline - now + 999) / 1000);
        pollfd p{fd, events, 0};
        int r = ::poll(&p, 1, left);
        if (r < 0 && errno == EINTR)
            continue;
        return r;
    }
}

} // namespace

Result<UniqueFd> listen_tcp(uint16_t port) {
    UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!fd)
        return Err(errno, errno_str("socket"));
    int one = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a = loopback(port);
    if (::bind(fd.get(), reinterpret_cast<sockaddr *>(&a), sizeof a) < 0)
        return Err(
            errno,
            errno_str(("bind 127.0.0.1:" + std::to_string(port)).c_str()) +
                (errno == EADDRINUSE ? " (port busy; is another maya-testsend running?)" : ""));
    if (::listen(fd.get(), 4) < 0)
        return Err(errno, errno_str("listen"));
    return Ok(std::move(fd));
}

Result<UniqueFd> accept_one(int lfd, int timeout_ms) {
    int r = poll_one(lfd, POLLIN, timeout_ms);
    if (r == 0)
        return Err(ETIMEDOUT, "accept timed out after " + std::to_string(timeout_ms) + " ms");
    if (r < 0)
        return Err(errno, errno_str("poll"));
    int c = ::accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
    if (c < 0)
        return Err(errno, errno_str("accept"));
    return Ok(UniqueFd(c));
}

Result<UniqueFd> connect_tcp(uint16_t port, int timeout_ms) {
    const uint64_t deadline = now_us() + static_cast<uint64_t>(std::max(timeout_ms, 0)) * 1000u;
    int last_errno = ETIMEDOUT;
    for (;;) {
        UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        if (!fd)
            return Err(errno, errno_str("socket"));
        sockaddr_in a = loopback(port);
        int r = ::connect(fd.get(), reinterpret_cast<sockaddr *>(&a), sizeof a);
        if (r < 0 && errno == EINPROGRESS) {
            uint64_t now = now_us();
            int left = now >= deadline ? 0 : static_cast<int>((deadline - now) / 1000);
            if (poll_one(fd.get(), POLLOUT, left) > 0) {
                int soerr = 0;
                socklen_t len = sizeof soerr;
                ::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soerr, &len);
                errno = soerr;
                r = soerr == 0 ? 0 : -1;
            }
        }
        if (r == 0) {
            int fl = ::fcntl(fd.get(), F_GETFL);
            ::fcntl(fd.get(), F_SETFL, fl & ~O_NONBLOCK);
            return Ok(std::move(fd));
        }
        last_errno = errno;
        if (now_us() >= deadline)
            break;
        ::usleep(100 * 1000);
    }
    return Err(last_errno, "connect 127.0.0.1:" + std::to_string(port) +
                               " failed: " + std::strerror(last_errno));
}

bool set_nodelay(int fd) {
    int one = 1;
    return ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) == 0;
}

bool write_all(int fd, std::span<const uint8_t> data) {
    while (!data.empty()) {
        ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data = data.subspan(static_cast<std::size_t>(n));
    }
    return true;
}

Result<void> send_msg(int fd, uint8_t type, uint32_t seq, uint64_t t_us, uint32_t flags,
                      std::span<const uint8_t> payload, std::size_t chunk) {
    if (payload.size() > MAYA_MAX_PAYLOAD)
        return Err(EMSGSIZE, "payload exceeds MAYA_MAX_PAYLOAD");
    if (chunk == 0)
        chunk = 65536;
    auto hdr = proto::encode_header(type, static_cast<uint32_t>(payload.size()), seq, t_us, flags);
    if (!write_all(fd, hdr))
        return Err(errno ? errno : EPIPE, errno_str("write header"));
    while (!payload.empty()) {
        std::size_t n = std::min(chunk, payload.size());
        if (!write_all(fd, payload.first(n)))
            return Err(errno ? errno : EPIPE, errno_str("write payload"));
        payload = payload.subspan(n);
    }
    return Ok();
}

} // namespace maya::tools
