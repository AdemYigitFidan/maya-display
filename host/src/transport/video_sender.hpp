#pragma once
#include <sys/types.h>
#include <sys/uio.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "encoder.hpp"
#include "unique_fd.hpp"

namespace maya {

struct VideoSenderStats {
    uint64_t frames = 0, bytes = 0, rejected_oversize = 0, rejected_busy = 0,
             rejected_no_client = 0, write_errors = 0;
    uint32_t write_us_avg = 0, write_us_max = 0;
};

struct VideoSenderOptions {
    size_t buffer_bytes = 2u << 20;
    size_t chunk = 65536;
    // Frame fully written. Runs on the sender thread, AFTER the slot is freed.
    // Not called when a frame is abandoned (peer error / detach).
    std::function<void()> on_idle;
    // Write error (EPIPE/ECONNRESET/...) or peer close while idle: once per attached socket, on the
    // sender thread.
    std::function<void()> on_disconnect;
    // Test injection; default is sendmsg(MSG_NOSIGNAL).
    std::function<ssize_t(int, const iovec *, int)> writev_fn;
};

// Single-frame slot + dedicated sender thread (K-14: never truncates, never drops an accepted
// frame; new frames are rejected while the slot is busy).
class VideoSender {
  public:
    explicit VideoSender(VideoSenderOptions opts);
    ~VideoSender();
    VideoSender(const VideoSender &) = delete;
    VideoSender &operator=(const VideoSender &) = delete;

    // Thread-safe. The socket is switched to non-blocking mode.
    void attach(UniqueFd sock);
    void detach();
    // Encode thread only. Copies the frame into the sender's own buffer.
    bool try_submit(const EncodedFrame &f, uint64_t t_capture_us, uint32_t seq);
    VideoSenderStats stats() const;
    // False when the sender could not be set up (no eventfd): attach() then closes the socket.
    bool ok() const { return static_cast<bool>(evfd_); }
    // True once no frame is in flight (the accepted frame was fully written, or there is no
    // client / the frame was abandoned); false when timeout_ms elapsed first (peer not reading).
    // Polls every ~1 ms; call from the producer/session thread.
    bool wait_idle(int timeout_ms) const;

  private:
    enum SlotState : int { Empty = 0, Ready = 1 };
    void run();
    void wake();
    // Writes the ready frame as far as possible. Returns true when the sender must wait for
    // POLLOUT.
    bool service();
    // The peer closed (or shut down) socket number `gen` while no write noticed it.
    void peer_gone(uint64_t gen);

    VideoSenderOptions opts_;
    std::vector<uint8_t> buf_; // [24 B header | buffer_bytes]
    UniqueFd evfd_;

    std::atomic<int> state_{Empty}; // Empty: producer owns buf_; Ready: sender owns buf_
    std::atomic<bool> has_client_{false};
    std::atomic<bool> stop_{false};

    std::mutex mu_; // guards sock_ and the write position
    UniqueFd sock_;
    uint64_t sock_gen_ = 0; // bumped on attach/detach: a poll result belongs to one socket
    size_t total_ = 0, off_ = 0;
    uint64_t write_start_us_ = 0;

    std::atomic<uint64_t> frames_{0}, bytes_{0}, rej_oversize_{0}, rej_busy_{0}, rej_no_client_{0},
        write_errors_{0}, write_us_sum_{0}, write_us_max_{0};

    std::thread thread_; // last: started after everything else is constructed
};

} // namespace maya
