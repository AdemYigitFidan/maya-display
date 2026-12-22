#include "video_sender.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "clock.hpp"
#include "log.hpp"
#include "maya_proto_codec.hpp"

namespace maya {

namespace {
ssize_t default_writev(int fd, const iovec *iov, int cnt) {
    msghdr m{};
    m.msg_iov = const_cast<iovec *>(iov);
    m.msg_iovlen = static_cast<size_t>(cnt);
    return ::sendmsg(fd, &m, MSG_NOSIGNAL);
}
} // namespace

VideoSender::VideoSender(VideoSenderOptions opts) : opts_(std::move(opts)) {
    if (!opts_.writev_fn)
        opts_.writev_fn = default_writev;
    if (opts_.chunk == 0)
        opts_.chunk = 65536;
    buf_.resize(MAYA_HEADER_SIZE + opts_.buffer_bytes);
    evfd_.reset(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    if (!evfd_) { // without it the thread could never be woken, not even to be joined
        MAYA_LOG(LogLevel::Error, "video", "eventfd failed: %s", std::strerror(errno));
        return;
    }
    thread_ = std::thread([this] { run(); });
}

VideoSender::~VideoSender() {
    stop_.store(true, std::memory_order_release);
    wake();
    if (thread_.joinable())
        thread_.join();
}

void VideoSender::wake() {
    uint64_t one = 1;
    ssize_t r = ::write(evfd_.get(), &one, sizeof one);
    (void)r; // EAGAIN means the counter is already non-zero: the thread will wake anyway
}

void VideoSender::attach(UniqueFd sock) {
    if (!ok())
        return; // `sock` closes: the peer sees the failure
    if (sock) {
        int fl = ::fcntl(sock.get(), F_GETFL, 0);
        if (fl >= 0)
            ::fcntl(sock.get(), F_SETFL, fl | O_NONBLOCK);
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        sock_ = std::move(sock);
        ++sock_gen_;
        has_client_.store(static_cast<bool>(sock_), std::memory_order_release);
        // A frame queued for the previous socket is abandoned (never half-sent on a new one).
        if (state_.load(std::memory_order_acquire) == Ready) {
            state_.store(Empty, std::memory_order_release);
        }
        off_ = 0;
    }
    wake();
}

void VideoSender::detach() {
    {
        std::lock_guard<std::mutex> l(mu_);
        has_client_.store(false, std::memory_order_release);
        sock_.reset();
        ++sock_gen_;
        if (state_.load(std::memory_order_acquire) == Ready)
            state_.store(Empty, std::memory_order_release);
        off_ = 0;
    }
    wake();
}

bool VideoSender::wait_idle(int timeout_ms) const {
    const uint64_t deadline = now_us() + static_cast<uint64_t>(std::max(timeout_ms, 0)) * 1000u;
    for (;;) {
        if (state_.load(std::memory_order_acquire) == Empty ||
            !has_client_.load(std::memory_order_acquire))
            return true;
        if (now_us() >= deadline)
            return false;
        ::usleep(1000);
    }
}

bool VideoSender::try_submit(const EncodedFrame &f, uint64_t t_capture_us, uint32_t seq) {
    if (f.data.size() > opts_.buffer_bytes) {
        rej_oversize_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!has_client_.load(std::memory_order_acquire)) {
        rej_no_client_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (state_.load(std::memory_order_acquire) != Empty) {
        rej_busy_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    uint32_t flags = 0;
    if (f.keyframe)
        flags |= MAYA_FLAG_KEYFRAME | MAYA_FLAG_CODEC_CONFIG;
    if (f.refinement)
        flags |= MAYA_FLAG_REFINEMENT;
    auto hdr = proto::encode_header(MAYA_MSG_VIDEO_AU, static_cast<uint32_t>(f.data.size()), seq,
                                    t_capture_us, flags);
    std::memcpy(buf_.data(), hdr.data(), hdr.size());
    if (!f.data.empty())
        std::memcpy(buf_.data() + MAYA_HEADER_SIZE, f.data.data(), f.data.size());
    {
        std::lock_guard<std::mutex> l(mu_);
        if (!sock_) { // detached meanwhile
            rej_no_client_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        total_ = MAYA_HEADER_SIZE + f.data.size();
        off_ = 0;
        write_start_us_ = 0;
        // Publish: the buffer contents are visible to the sender thread via release/acquire.
        state_.store(Ready, std::memory_order_release);
    }
    wake();
    return true;
}

bool VideoSender::service() {
    bool completed = false, disconnected = false, blocked = false;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (state_.load(std::memory_order_acquire) != Ready || !sock_)
            return false;
        if (write_start_us_ == 0)
            write_start_us_ = now_us();
        while (off_ < total_) {
            iovec iov{buf_.data() + off_, std::min(opts_.chunk, total_ - off_)};
            ssize_t n = opts_.writev_fn(sock_.get(), &iov, 1);
            if (n > 0) {
                off_ += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                blocked = true;
                break;
            }
            // Error (or a zero-byte write): drop the socket, abandon the frame.
            MAYA_LOG(LogLevel::Warn, "video", "write failed: %s",
                     n < 0 ? std::strerror(errno) : "0");
            write_errors_.fetch_add(1, std::memory_order_relaxed);
            has_client_.store(false, std::memory_order_release);
            sock_.reset();
            off_ = 0;
            state_.store(Empty, std::memory_order_release);
            disconnected = true;
            break;
        }
        if (!blocked && !disconnected) {
            uint64_t us = now_us() - write_start_us_;
            frames_.fetch_add(1, std::memory_order_relaxed);
            bytes_.fetch_add(total_, std::memory_order_relaxed);
            write_us_sum_.fetch_add(us, std::memory_order_relaxed);
            uint64_t cur = write_us_max_.load(std::memory_order_relaxed);
            if (us > cur)
                write_us_max_.store(us, std::memory_order_relaxed);
            off_ = 0;
            state_.store(Empty, std::memory_order_release); // free the slot BEFORE on_idle
            completed = true;
        }
    }
    if (disconnected && opts_.on_disconnect)
        opts_.on_disconnect();
    if (completed && opts_.on_idle)
        opts_.on_idle();
    return blocked;
}

void VideoSender::peer_gone(uint64_t gen) {
    {
        std::lock_guard<std::mutex> l(mu_);
        if (gen != sock_gen_ || !sock_)
            return; // replaced, or already dropped by a failed write
        has_client_.store(false, std::memory_order_release);
        sock_.reset();
        off_ = 0;
        state_.store(Empty, std::memory_order_release); // abandoned: no on_idle
    }
    MAYA_LOG(LogLevel::Info, "video", "peer closed the video socket");
    if (opts_.on_disconnect)
        opts_.on_disconnect();
}

void VideoSender::run() {
    bool want_out = false;
    while (!stop_.load(std::memory_order_acquire)) {
        pollfd p[2];
        p[0] = {evfd_.get(), POLLIN, 0};
        nfds_t nfds = 1;
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> l(mu_);
            // Watched while idle too (POLLRDHUP), so a vanished peer is noticed without a write.
            // If it is closed concurrently poll may report POLLNVAL or wake spuriously; service()
            // and peer_gone() re-validate under the lock.
            if (sock_) {
                gen = sock_gen_;
                p[nfds++] = {sock_.get(), static_cast<short>(POLLRDHUP | (want_out ? POLLOUT : 0)),
                             0};
            }
        }
        int r = ::poll(p, nfds, -1);
        if (r < 0) {
            if (errno != EINTR)
                break;
            continue;
        }
        if (p[0].revents & POLLIN) {
            uint64_t v;
            ssize_t rr = ::read(evfd_.get(), &v, sizeof v);
            (void)rr;
        }
        if (stop_.load(std::memory_order_acquire))
            break;
        want_out = service(); // first: a pending write reports the error itself
        if (nfds == 2 && (p[1].revents & (POLLRDHUP | POLLHUP | POLLERR)))
            peer_gone(gen);
    }
}

VideoSenderStats VideoSender::stats() const {
    VideoSenderStats s;
    s.frames = frames_.load(std::memory_order_relaxed);
    s.bytes = bytes_.load(std::memory_order_relaxed);
    s.rejected_oversize = rej_oversize_.load(std::memory_order_relaxed);
    s.rejected_busy = rej_busy_.load(std::memory_order_relaxed);
    s.rejected_no_client = rej_no_client_.load(std::memory_order_relaxed);
    s.write_errors = write_errors_.load(std::memory_order_relaxed);
    s.write_us_max = static_cast<uint32_t>(write_us_max_.load(std::memory_order_relaxed));
    s.write_us_avg =
        s.frames ? static_cast<uint32_t>(write_us_sum_.load(std::memory_order_relaxed) / s.frames)
                 : 0;
    return s;
}

} // namespace maya
