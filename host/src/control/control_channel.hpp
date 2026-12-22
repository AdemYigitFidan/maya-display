#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <vector>

#include "clock.hpp"
#include "clock_sync.hpp"
#include "maya_proto.h"
#include "unique_fd.hpp"

namespace maya {

// All handlers run on the control thread with no channel lock held. They must not call stop().
struct ControlHandlers {
    std::function<void(const MayaHello &)> on_hello; // n_refresh/n_codecs clamped
    std::function<void(uint32_t reason)> on_request_idr;
    std::function<void(const MayaStats &)> on_stats; // n_samples <= MAYA_MAX_FRAME_SAMPLES
    std::function<void(uint32_t reason)> on_bye;
    std::function<void()>
        on_closed; // EOF / error / protocol error; once per start(); not on stop()
};

// Host side of the control socket: one thread, poll(socket, wake eventfd).
// Outbound: bounded queue (CONFIG/BYE/PING never dropped, only CURSOR_SHAPE may drop) plus a
// separate latest-wins CURSOR_POS slot that is sent between queued messages, so a CURSOR_POS can
// reach the client before the CURSOR_SHAPE it names and `seq` is not monotonic on the wire. At
// most one PING waits in the queue (a newer one refreshes it in place).
// Inbound: a PONG counts only if it answers an outstanding PING; nothing is dispatched after an
// internal BYE.
// Threading: send_*() are safe from any thread; start()/stop() belong to one owner thread and
// must not be called from a handler.
class ControlChannel {
  public:
    static constexpr size_t kQueueLimitBytes = 256 * 1024;

    // max_poll_ms bounds one poll() wait in real time (tests with an injected clock use a small
    // value so PING due-ness is re-evaluated against the fake clock).
    explicit ControlChannel(ControlHandlers h, std::function<uint64_t()> clock = now_us,
                            int max_poll_ms = 1000);
    ~ControlChannel();
    ControlChannel(const ControlChannel &) = delete;
    ControlChannel &operator=(const ControlChannel &) = delete;

    // Takes the (connected) socket and starts the thread. Joins a previous run first.
    void start(UniqueFd sock);
    // Joins the thread and closes the socket. Safe when the peer never reads. Idempotent.
    void stop();

    // False when not running or already closing. Never dropped once queued.
    bool send_config(const MayaConfig &);
    bool send_bye(uint32_t reason);
    // Dropped (and counted) when the queue is full.
    void send_cursor_shape(const MayaCursorShape &, std::span<const uint32_t> argb);
    void send_cursor_pos(const MayaCursorPos &);

    // Control-thread state: read from other threads only while stopped (or from handlers).
    ClockSync &clock_sync() { return sync_; }
    uint64_t skipped_unknown() const { return skipped_.load(std::memory_order_relaxed); }
    uint64_t dropped_shapes() const { return dropped_shapes_.load(std::memory_order_relaxed); }

  private:
    void run(uint64_t ping_start_us);
    bool enqueue(uint8_t type, std::span<const uint8_t> payload, bool droppable, bool closing);
    void wake();
    bool flush(bool &blocked);
    bool has_pending();
    void send_ping(uint64_t now);
    // True (once) when t0 belongs to a PING that has not been answered yet.
    bool take_outstanding_ping(uint64_t t0);
    bool dispatch(uint8_t type, std::span<const uint8_t> payload);
    void queue_internal_bye();

    ControlHandlers h_;
    std::function<uint64_t()> clock_;
    int max_poll_ms_;
    ClockSync sync_;

    UniqueFd sock_, wake_fd_;
    std::thread thr_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> skipped_{0}, dropped_shapes_{0};

    std::mutex mu_;
    bool active_ = false;  // guarded by mu_
    bool closing_ = false; // guarded by mu_; set by the thread after an internal BYE
    std::deque<std::vector<uint8_t>> q_;
    size_t q_bytes_ = 0;
    std::vector<uint8_t> pos_msg_;
    bool has_pos_ = false;
    uint32_t seq_ = 0; // guarded by mu_

    // Control-thread only.
    static constexpr size_t kOutstandingPings = 16;
    std::array<std::optional<uint64_t>, kOutstandingPings> pings_{};
    size_t next_ping_ = 0;
    bool broken_ = false; // an internal BYE is queued: ignore further input
    std::vector<uint8_t> out_;
    size_t out_off_ = 0;
    std::vector<uint8_t> scratch_;
};

} // namespace maya
