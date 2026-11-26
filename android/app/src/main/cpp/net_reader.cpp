#include "net_reader.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#include "core/clock.hpp"
#include "log.hpp"

namespace maya::client {

namespace {
constexpr size_t kVideoScratch = 4u << 20; // header + 2 MiB AU with headroom
constexpr size_t kControlScratch = 256u << 10;
} // namespace

NetReader::NetReader(AuPool &pool, AuQueue &queue, Event &au_ready, NetCallbacks &cb,
                     NetConfig cfg)
    : pool_(pool), queue_(queue), au_ready_(au_ready), cb_(cb), cfg_(cfg),
      video_scratch_(new uint8_t[kVideoScratch]), control_scratch_(new uint8_t[kControlScratch]) {}

NetReader::~NetReader() { stop(); }

void NetReader::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true))
        return;
    thread_ = std::thread([this] { run(); });
}

void NetReader::stop() {
    running_.store(false);
    shutdown_both();
    {
        std::lock_guard<std::mutex> l(wait_mu_);
        wait_cv_.notify_all();
    }
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
        thread_.join();
}

void NetReader::shutdown_both() {
    std::lock_guard<std::mutex> l(fd_mu_);
    if (vfd_ >= 0)
        ::shutdown(vfd_, SHUT_RDWR);
    if (cfd_ >= 0)
        ::shutdown(cfd_, SHUT_RDWR);
}

bool NetReader::send(uint8_t type, std::span<const uint8_t> payload) {
    std::lock_guard<std::mutex> l(send_mu_);
    if (tx_fd_ < 0)
        return false;
    auto hdr = proto::encode_header(type, static_cast<uint32_t>(payload.size()), tx_seq_, 0, 0);
    iovec iov[2] = {{hdr.data(), hdr.size()},
                    {const_cast<uint8_t *>(payload.data()), payload.size()}};
    int n_iov = payload.empty() ? 1 : 2;
    size_t total = hdr.size() + payload.size();
    size_t sent = 0;
    while (sent < total) {
        msghdr m{};
        // Rebuild the iovec view after a partial write.
        iovec cur[2];
        int ci = 0;
        size_t skip = sent;
        for (int i = 0; i < n_iov; ++i) {
            if (skip >= iov[i].iov_len) {
                skip -= iov[i].iov_len;
                continue;
            }
            cur[ci].iov_base = static_cast<uint8_t *>(iov[i].iov_base) + skip;
            cur[ci].iov_len = iov[i].iov_len - skip;
            skip = 0;
            ++ci;
        }
        m.msg_iov = cur;
        m.msg_iovlen = static_cast<size_t>(ci);
        ssize_t r = ::sendmsg(tx_fd_, &m, MSG_NOSIGNAL);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (r == 0)
            return false;
        sent += static_cast<size_t>(r);
    }
    ++tx_seq_;
    return true;
}

int NetReader::connect_to(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    int r;
    do {
        r = ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a);
    } while (r < 0 && errno == EINTR);
    if (r != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

void NetReader::sleep_retry() {
    std::unique_lock<std::mutex> l(wait_mu_);
    wait_cv_.wait_for(l, std::chrono::milliseconds(cfg_.retry_ms),
                      [this] { return !running_.load(); });
}

void NetReader::run() {
    if (setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -8) != 0)
        MAYA_LOGW("setpriority(-8) failed: %s", std::strerror(errno));

    while (running_.load()) {
        int v = connect_to(cfg_.video_port);
        if (v < 0) {
            sleep_retry();
            continue;
        }
        {
            std::lock_guard<std::mutex> l(fd_mu_);
            vfd_ = v;
        }
        int c = running_.load() ? connect_to(cfg_.control_port) : -1;
        if (c < 0) {
            {
                std::lock_guard<std::mutex> l(fd_mu_);
                vfd_ = -1;
            }
            ::close(v);
            sleep_retry();
            continue;
        }
        {
            std::lock_guard<std::mutex> l(fd_mu_);
            cfd_ = c;
        }
        if (!running_.load()) // stop() may have raced before cfd_ was published
            shutdown_both();

        {
            std::lock_guard<std::mutex> l(send_mu_);
            tx_fd_ = c;
            tx_seq_ = 0;
        }
        MAYA_LOGI("connected (video=%d control=%d)", v, c);
        if (running_.load())
            cb_.on_connected();

        std::thread ctl([this, c] { control_loop(c); });
        if (running_.load())
            video_loop(v);
        shutdown_both();
        ctl.join();
        {
            // After shutdown a blocked send() has returned; clear before closing the fd.
            std::lock_guard<std::mutex> l(send_mu_);
            tx_fd_ = -1;
        }
        {
            std::lock_guard<std::mutex> l(fd_mu_);
            ::close(vfd_);
            ::close(cfd_);
            vfd_ = cfd_ = -1;
        }
        cb_.on_disconnected();
        MAYA_LOGI("disconnected");
        if (running_.load())
            sleep_retry();
    }
}

void NetReader::control_loop(int fd) {
    proto::StreamReassembler re({control_scratch_.get(), kControlScratch});
    while (running_.load()) {
        pollfd p{fd, POLLIN, 0};
        int r = ::poll(&p, 1, 100);
        if (r < 0 && errno != EINTR)
            break;
        if (r > 0) {
            if (p.revents & (POLLERR | POLLNVAL))
                break;
            if (p.revents & (POLLIN | POLLHUP)) {
                auto area = re.write_area();
                if (area.empty())
                    break;
                ssize_t n = ::recv(fd, area.data(), area.size(), 0);
                if (n < 0 && (errno == EINTR || errno == EAGAIN))
                    continue;
                if (n <= 0)
                    break;
                re.commit(static_cast<size_t>(n));
                proto::MessageView mv;
                while (re.next(mv))
                    cb_.on_control_message(mv);
                if (re.error() != proto::ProtoError::None) {
                    MAYA_LOGE("control protocol error %d", static_cast<int>(re.error()));
                    break;
                }
            }
        }
        cb_.on_tick(now_us());
    }
    // Wake the video reader so the supervisor can reconnect.
    shutdown_both();
}

void NetReader::video_loop(int fd) {
    proto::StreamReassembler re({video_scratch_.get(), kVideoScratch});
    bool have_seq = false;
    uint32_t expect_seq = 0;
    while (running_.load()) {
        auto area = re.write_area();
        if (area.empty())
            break;
        ssize_t n = ::recv(fd, area.data(), area.size(), 0);
        const uint64_t t_recv = now_us();
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        re.commit(static_cast<size_t>(n));
        proto::MessageView mv;
        while (re.next(mv)) {
            if (mv.hdr.type != MAYA_MSG_VIDEO_AU)
                continue;
            // Checked before acquiring: releasing a slot from this thread would make it a second
            // producer on the pool's free list (the decoder worker is the only releaser).
            if (mv.payload.size() > pool_.slot_bytes()) {
                MAYA_LOGE("AU %u too large (%zu > %u)", mv.hdr.seq, mv.payload.size(),
                          pool_.slot_bytes());
                return;
            }
            AuSlot *s = nullptr;
            while (running_.load() && !(s = pool_.acquire_wait(50))) {
            }
            if (!s)
                return;
            std::memcpy(s->data, mv.payload.data(), mv.payload.size());
            s->size = static_cast<uint32_t>(mv.payload.size());
            s->seq = mv.hdr.seq;
            s->flags = mv.hdr.flags;
            s->t_capture_us = mv.hdr.t_capture_us;
            s->t_recv_us = t_recv;
            if (have_seq && mv.hdr.seq != expect_seq) {
                seq_gaps.fetch_add(1, std::memory_order_relaxed);
                MAYA_LOGW("video seq gap: expected %u got %u", expect_seq, mv.hdr.seq);
            }
            have_seq = true;
            expect_seq = mv.hdr.seq + 1;
            queue_.try_push(s); // pool <= queue capacity: cannot fail
            aus_received.fetch_add(1, std::memory_order_relaxed);
            if (cfg_.recv_counter)
                cfg_.recv_counter->fetch_add(1, std::memory_order_relaxed);
            au_ready_.signal();
        }
        if (re.error() != proto::ProtoError::None) {
            MAYA_LOGE("video protocol error %d", static_cast<int>(re.error()));
            break;
        }
    }
}

} // namespace maya::client
