#include "stream_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <thread>

#include "clock.hpp"
#include "log.hpp"

namespace maya {

namespace {
constexpr const char *kMod = "server";
constexpr std::chrono::milliseconds kAcceptBackoff{100};

const char *name_of(Channel c) { return c == Channel::Video ? "video" : "control"; }

Result<UniqueFd> listen_loopback(uint16_t port, uint16_t &bound) {
    UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
        return Err(errno, std::string("socket: ") + std::strerror(errno));
    int one = 1;
    ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd.get(), reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        int e = errno;
        return Err(e, "bind 127.0.0.1:" + std::to_string(port) + ": " + std::strerror(e));
    }
    if (::listen(fd.get(), 4) != 0) {
        int e = errno;
        return Err(e, "listen 127.0.0.1:" + std::to_string(port) + ": " + std::strerror(e));
    }
    socklen_t l = sizeof a;
    if (::getsockname(fd.get(), reinterpret_cast<sockaddr *>(&a), &l) != 0)
        return Err(errno, std::string("getsockname: ") + std::strerror(errno));
    bound = ntohs(a.sin_port);
    return fd;
}
} // namespace

size_t video_sndbuf_bytes(const RcConfig &rc) { return 2u * static_cast<size_t>(rc.p_cap_bytes); }

Result<std::unique_ptr<StreamServer>>
StreamServer::create(uint16_t video_port, uint16_t control_port, size_t video_sndbuf) {
    std::unique_ptr<StreamServer> s(new StreamServer());
    s->video_sndbuf_ = video_sndbuf;
    s->epoll_.reset(::epoll_create1(EPOLL_CLOEXEC));
    if (!s->epoll_)
        return Err(errno, std::string("epoll_create1: ") + std::strerror(errno));
    const uint16_t ports[2] = {video_port, control_port};
    for (unsigned i = 0; i < 2; ++i) {
        Slot &sl = s->slots_[i];
        auto l = listen_loopback(ports[i], sl.port);
        if (!l.ok())
            return l.error();
        sl.listener = std::move(l).value();
        epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.u32 = i;
        if (::epoll_ctl(s->epoll_.get(), EPOLL_CTL_ADD, sl.listener.get(), &ev) != 0)
            return Err(errno, std::string("epoll_ctl: ") + std::strerror(errno));
    }
    return s;
}

StreamServer::~StreamServer() = default;

void StreamServer::accept_all(Channel c) {
    Slot &sl = slot(c);
    for (;;) {
        UniqueFd cl(::accept4(sl.listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        if (!cl) {
            if (errno == EINTR || errno == ECONNABORTED)
                continue;
            const int e = errno;
            if (e == EMFILE || e == ENFILE || e == ENOBUFS || e == ENOMEM) {
                // The connection stays queued and the listener stays readable: without a pause
                // the caller's poll loop would spin on it.
                if (accept_throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log)
                    MAYA_LOG(LogLevel::Warn, kMod, "accept(%s): %s; backing off", name_of(c),
                             std::strerror(e));
                std::this_thread::sleep_for(kAcceptBackoff);
            } else if (e != EAGAIN && e != EWOULDBLOCK) {
                MAYA_LOG(LogLevel::Warn, kMod, "accept(%s): %s", name_of(c), std::strerror(e));
            }
            return;
        }
        if (sl.busy) {
            ++sl.rejected;
            MAYA_LOG(LogLevel::Warn, kMod, "%s channel busy: rejected connection (total %llu)",
                     name_of(c), static_cast<unsigned long long>(sl.rejected));
            continue; // cl closes
        }
        int one = 1;
        ::setsockopt(cl.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        if (c == Channel::Video && video_sndbuf_ > 0) {
            int sz = static_cast<int>(video_sndbuf_);
            if (::setsockopt(cl.get(), SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz) != 0)
                MAYA_LOG(LogLevel::Warn, kMod, "SO_SNDBUF: %s", std::strerror(errno));
            // The kernel doubles the request and caps it at net.core.wmem_max.
            int got = 0;
            socklen_t len = sizeof got;
            if (::getsockopt(cl.get(), SOL_SOCKET, SO_SNDBUF, &got, &len) == 0)
                MAYA_LOG(LogLevel::Info, kMod, "video SO_SNDBUF: requested %d, effective %d", sz,
                         got);
        }
        sl.pending = std::move(cl);
        sl.busy = true;
        MAYA_LOG(LogLevel::Info, kMod, "%s client accepted", name_of(c));
    }
}

Result<void> StreamServer::poll_once(int timeout_ms) {
    epoll_event evs[2];
    int n;
    do {
        n = ::epoll_wait(epoll_.get(), evs, 2, timeout_ms);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return Err(errno, std::string("epoll_wait: ") + std::strerror(errno));
    for (int i = 0; i < n; ++i)
        accept_all(evs[i].data.u32 == 0 ? Channel::Video : Channel::Control);
    return Ok();
}

std::optional<UniqueFd> StreamServer::take(Channel c) {
    Slot &sl = slot(c);
    if (!sl.pending)
        return std::nullopt;
    return std::move(sl.pending);
}

void StreamServer::release(Channel c) {
    Slot &sl = slot(c);
    sl.pending.reset();
    sl.busy = false;
}

} // namespace maya
