#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "log_throttle.hpp"

#include "rate_controller.hpp"
#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

enum class Channel { Video, Control };

// Kernel send buffer for the video socket: 2 * P-frame cap (one P frame in flight + one queued).
size_t video_sndbuf_bytes(const RcConfig &rc);

// Loopback-only listeners for the video and control channels (adb reverse delivers there).
// One client per channel: while a channel is occupied, further connections are accepted,
// logged, counted and closed immediately. Single-threaded; call from one thread only.
class StreamServer {
  public:
    // port 0 = ephemeral.
    static Result<std::unique_ptr<StreamServer>> create(uint16_t video_port, uint16_t control_port,
                                                        size_t video_sndbuf);
    ~StreamServer();
    StreamServer(const StreamServer &) = delete;
    StreamServer &operator=(const StreamServer &) = delete;

    uint16_t port(Channel c) const { return slot(c).port; }
    // The epoll fd: becomes readable when a connection is pending, so an outer poll() loop can
    // wait on it together with its own wake-up fds (then call poll_once(0)).
    int poll_fd() const { return epoll_.get(); }
    // Accepts pending connections (epoll, waits up to timeout_ms; 0 = non-blocking).
    Result<void> poll_once(int timeout_ms);
    // Takes the accepted client; the channel stays occupied until release().
    std::optional<UniqueFd> take(Channel c);
    // Marks the channel free so the next connection is accepted.
    void release(Channel c);
    uint64_t rejected(Channel c) const { return slot(c).rejected; }
    // Applies to subsequently accepted video sockets.
    void set_video_sndbuf(size_t bytes) { video_sndbuf_ = bytes; }

  private:
    struct Slot {
        UniqueFd listener;
        uint16_t port = 0;
        bool busy = false;
        uint64_t rejected = 0;
        UniqueFd pending;
    };
    StreamServer() = default;
    Slot &slot(Channel c) { return slots_[c == Channel::Video ? 0 : 1]; }
    const Slot &slot(Channel c) const { return slots_[c == Channel::Video ? 0 : 1]; }
    void accept_all(Channel c);

    Slot slots_[2];
    UniqueFd epoll_;
    size_t video_sndbuf_ = 0;
    LogThrottle accept_throttle_;
};

} // namespace maya
