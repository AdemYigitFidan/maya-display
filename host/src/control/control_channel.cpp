#include "control_channel.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

#include "log.hpp"
#include "maya_proto_codec.hpp"

namespace maya {

namespace {
constexpr const char *kMod = "control";
constexpr size_t kScratchBytes = 24 + 16 * 1024;
constexpr uint64_t kCloseFlushUs = 1'000'000; // real time allowed to flush the final BYE

template <class T> std::span<const uint8_t> bytes_of(const T &v) {
    return {reinterpret_cast<const uint8_t *>(&v), sizeof(T)};
}
} // namespace

ControlChannel::ControlChannel(ControlHandlers h, std::function<uint64_t()> clock, int max_poll_ms)
    : h_(std::move(h)), clock_(std::move(clock)), max_poll_ms_(max_poll_ms),
      scratch_(kScratchBytes) {
    wake_fd_.reset(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    pos_msg_.resize(MAYA_HEADER_SIZE + sizeof(MayaCursorPos));
}

ControlChannel::~ControlChannel() { stop(); }

void ControlChannel::wake() {
    const uint64_t one = 1;
    ssize_t r = ::write(wake_fd_.get(), &one, sizeof one);
    (void)r; // EAGAIN means the counter is already non-zero: a wake-up is pending
}

void ControlChannel::start(UniqueFd sock) {
    stop();
    ::fcntl(sock.get(), F_SETFL, ::fcntl(sock.get(), F_GETFL) | O_NONBLOCK);
    sock_ = std::move(sock);
    {
        std::lock_guard lk(mu_);
        q_.clear();
        q_bytes_ = 0;
        has_pos_ = false;
        closing_ = false;
        active_ = true;
    }
    out_.clear();
    out_off_ = 0;
    pings_ = {};
    next_ping_ = 0;
    broken_ = false;
    stop_.store(false);
    uint64_t drain;
    while (::read(wake_fd_.get(), &drain, sizeof drain) > 0) {
    }
    thr_ = std::thread([this, t = clock_()] { run(t); });
}

void ControlChannel::stop() {
    if (!thr_.joinable())
        return;
    stop_.store(true);
    wake();
    thr_.join();
    sock_.reset();
    std::lock_guard lk(mu_);
    active_ = false;
}

bool ControlChannel::enqueue(uint8_t type, std::span<const uint8_t> payload, bool droppable,
                             bool closing) {
    const size_t total = MAYA_HEADER_SIZE + payload.size();
    {
        std::lock_guard lk(mu_);
        if (!active_ || closing_)
            return false;
        if (droppable && q_bytes_ + total > kQueueLimitBytes) {
            dropped_shapes_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (type == MAYA_MSG_PING) {
            for (auto &m : q_) {
                proto::MsgHeaderView old{};
                if (!proto::decode_header(std::span<const uint8_t, 24>(m.data(), 24), old) ||
                    old.type != MAYA_MSG_PING)
                    continue;
                // Refresh the waiting PING in place (same seq, current time).
                auto hdr = proto::encode_header(type, static_cast<uint32_t>(payload.size()),
                                                old.seq, clock_(), 0);
                std::memcpy(m.data(), hdr.data(), hdr.size());
                std::memcpy(m.data() + hdr.size(), payload.data(), payload.size());
                return true;
            }
        }
        std::vector<uint8_t> m(total);
        auto hdr =
            proto::encode_header(type, static_cast<uint32_t>(payload.size()), seq_++, clock_(), 0);
        std::memcpy(m.data(), hdr.data(), hdr.size());
        if (!payload.empty())
            std::memcpy(m.data() + hdr.size(), payload.data(), payload.size());
        q_bytes_ += total;
        q_.push_back(std::move(m));
        if (closing)
            closing_ = true;
    }
    wake();
    return true;
}

bool ControlChannel::send_config(const MayaConfig &c) {
    return enqueue(MAYA_MSG_CONFIG, bytes_of(c), false, false);
}

bool ControlChannel::send_bye(uint32_t reason) {
    MayaBye b{reason};
    return enqueue(MAYA_MSG_BYE, bytes_of(b), false, false);
}

void ControlChannel::send_cursor_shape(const MayaCursorShape &s, std::span<const uint32_t> argb) {
    // Cheap early-out so a flood against a stalled peer costs no allocation.
    {
        std::lock_guard lk(mu_);
        if (q_bytes_ + MAYA_HEADER_SIZE + sizeof s + argb.size_bytes() > kQueueLimitBytes) {
            dropped_shapes_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    std::vector<uint8_t> payload(sizeof s + argb.size_bytes());
    std::memcpy(payload.data(), &s, sizeof s);
    if (!argb.empty())
        std::memcpy(payload.data() + sizeof s, argb.data(), argb.size_bytes());
    enqueue(MAYA_MSG_CURSOR_SHAPE, payload, true, false);
}

void ControlChannel::send_cursor_pos(const MayaCursorPos &p) {
    {
        std::lock_guard lk(mu_);
        if (!active_ || closing_)
            return;
        auto hdr = proto::encode_header(MAYA_MSG_CURSOR_POS, sizeof p, seq_++, clock_(), 0);
        std::memcpy(pos_msg_.data(), hdr.data(), hdr.size());
        std::memcpy(pos_msg_.data() + hdr.size(), &p, sizeof p);
        has_pos_ = true;
    }
    wake();
}

void ControlChannel::send_ping(uint64_t now) {
    const MayaPing ping{now};
    if (!enqueue(MAYA_MSG_PING, bytes_of(ping), false, false))
        return;
    pings_[next_ping_] = now;
    next_ping_ = (next_ping_ + 1) % kOutstandingPings;
}

bool ControlChannel::take_outstanding_ping(uint64_t t0) {
    for (auto &p : pings_)
        if (p == t0) {
            p.reset();
            return true;
        }
    return false;
}

void ControlChannel::queue_internal_bye() {
    broken_ = true;
    MayaBye b{MAYA_BYE_REASON_INTERNAL};
    if (!enqueue(MAYA_MSG_BYE, bytes_of(b), false, true)) {
        std::lock_guard lk(mu_);
        closing_ = true;
    }
}

bool ControlChannel::has_pending() {
    if (out_off_ < out_.size())
        return true;
    std::lock_guard lk(mu_);
    return has_pos_ || !q_.empty();
}

// Writes as much as the socket takes. Returns false on a fatal write error.
bool ControlChannel::flush(bool &blocked) {
    blocked = false;
    for (;;) {
        if (out_off_ >= out_.size()) {
            out_.clear();
            out_off_ = 0;
            std::lock_guard lk(mu_);
            if (has_pos_) {
                out_.assign(pos_msg_.begin(), pos_msg_.end());
                has_pos_ = false;
            } else if (!q_.empty()) {
                out_ = std::move(q_.front());
                q_.pop_front();
                q_bytes_ -= out_.size();
            } else {
                return true;
            }
        }
        ssize_t n = ::send(sock_.get(), out_.data() + out_off_, out_.size() - out_off_,
                           MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                blocked = true;
                return true;
            }
            MAYA_LOG(LogLevel::Warn, kMod, "send failed: %s", std::strerror(errno));
            return false;
        }
        out_off_ += static_cast<size_t>(n);
    }
}

// Returns false when the channel must close (malformed HELLO is handled by an internal BYE).
bool ControlChannel::dispatch(uint8_t type, std::span<const uint8_t> payload) {
    switch (type) {
    case MAYA_MSG_HELLO: {
        MayaHello hello;
        if (!proto::read_payload(payload, hello)) {
            MAYA_LOG(LogLevel::Warn, kMod, "short HELLO (%zu bytes); sending BYE(INTERNAL)",
                     payload.size());
            queue_internal_bye();
            return true;
        }
        hello.n_refresh = std::min<uint8_t>(hello.n_refresh, MAYA_MAX_REFRESH);
        hello.n_codecs = std::min<uint8_t>(hello.n_codecs, MAYA_MAX_CODECS);
        hello.decoder_name[MAYA_DECODER_NAME_LEN - 1] = '\0';
        if (h_.on_hello)
            h_.on_hello(hello);
        break;
    }
    case MAYA_MSG_REQUEST_IDR: {
        MayaRequestIdr r{};
        proto::read_payload(payload, r);
        if (h_.on_request_idr)
            h_.on_request_idr(r.reason);
        break;
    }
    case MAYA_MSG_STATS: {
        constexpr size_t kHead = offsetof(MayaStats, samples);
        if (payload.size() < kHead)
            break;
        MayaStats st{};
        std::memcpy(&st, payload.data(), std::min(payload.size(), sizeof st));
        const size_t have = (payload.size() - kHead) / sizeof(MayaFrameSample);
        st.n_samples =
            static_cast<uint32_t>(std::min<size_t>({st.n_samples, MAYA_MAX_FRAME_SAMPLES, have}));
        if (h_.on_stats)
            h_.on_stats(st);
        break;
    }
    case MAYA_MSG_BYE: {
        MayaBye b{};
        proto::read_payload(payload, b);
        if (h_.on_bye)
            h_.on_bye(b.reason);
        break;
    }
    case MAYA_MSG_PONG: {
        const uint64_t t3 = clock_();
        MayaPong p;
        if (!proto::read_payload(payload, p) || !take_outstanding_ping(p.t0_host_us))
            break;
        sync_.add(ntp_sample(p.t0_host_us, p.t1_client_rx_us, p.t2_client_tx_us, t3));
        break;
    }
    default: // PING / CONFIG / VIDEO_AU / CURSOR_* are host->client only; ignore
        break;
    }
    return true;
}

void ControlChannel::run(uint64_t ping_start_us) {
    proto::StreamReassembler re(scratch_);
    PingSchedule sched(ping_start_us);
    bool peer_closed = false;
    uint64_t close_deadline_us = 0; // real time; 0 = not closing

    while (!stop_.load()) {
        const uint64_t now = clock_();
        if (sched.due(now)) {
            send_ping(now);
            sched.sent(now);
        }
        bool blocked = false;
        if (!flush(blocked)) {
            peer_closed = true;
            break;
        }
        {
            std::lock_guard lk(mu_);
            if (closing_ && close_deadline_us == 0)
                close_deadline_us = now_us() + kCloseFlushUs;
        }
        if (close_deadline_us != 0 && (!has_pending() || now_us() >= close_deadline_us)) {
            peer_closed = true; // internal close
            break;
        }

        int timeout = max_poll_ms_;
        const uint64_t nxt = sched.next_us();
        if (nxt > now)
            timeout = static_cast<int>(
                std::min<uint64_t>(static_cast<uint64_t>(timeout), (nxt - now + 999) / 1000));
        else
            timeout = 0;
        pollfd fds[2] = {
            {sock_.get(), static_cast<short>(POLLIN | (has_pending() ? POLLOUT : 0)), 0},
            {wake_fd_.get(), POLLIN, 0}};
        int pr = ::poll(fds, 2, timeout);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            peer_closed = true;
            break;
        }
        if (fds[1].revents & POLLIN) {
            uint64_t d;
            ssize_t r = ::read(wake_fd_.get(), &d, sizeof d);
            (void)r;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            auto area = re.write_area();
            if (area.empty()) {
                MAYA_LOG(LogLevel::Warn, kMod, "reassembler error %d",
                         static_cast<int>(re.error()));
                peer_closed = true;
                break;
            }
            ssize_t n = ::recv(sock_.get(), area.data(), area.size(), MSG_DONTWAIT);
            if (n == 0) {
                peer_closed = true;
                break;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                    continue;
                peer_closed = true;
                break;
            }
            re.commit(static_cast<size_t>(n));
            proto::MessageView m;
            while (!broken_ && re.next(m)) {
                skipped_.store(re.skipped_unknown(), std::memory_order_relaxed);
                dispatch(m.hdr.type, m.payload);
            }
            skipped_.store(re.skipped_unknown(), std::memory_order_relaxed);
            if (re.error() != proto::ProtoError::None) {
                MAYA_LOG(LogLevel::Warn, kMod, "control stream error %d",
                         static_cast<int>(re.error()));
                peer_closed = true;
                break;
            }
        }
    }

    const bool by_stop = stop_.load();
    if (by_stop) {
        // Best-effort: a BYE queued right before stop() still reaches a peer that is reading.
        bool blocked = false;
        (void)flush(blocked);
    }
    {
        std::lock_guard lk(mu_);
        active_ = false;
    }
    if (!by_stop) {
        sock_.reset();
        if (peer_closed && h_.on_closed)
            h_.on_closed();
    }
}

} // namespace maya
