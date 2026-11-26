#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <thread>

#include "core/au_pool.hpp"
#include "core/event.hpp"
#include "maya_proto_codec.hpp"

namespace maya::client {

struct ControlTx {
    virtual ~ControlTx() = default;
    virtual bool send(uint8_t type, std::span<const uint8_t> payload) = 0;
};

struct NetCallbacks {
    virtual ~NetCallbacks() = default;
    virtual void on_connected() = 0; // both sockets connected
    virtual void on_control_message(const proto::MessageView &) = 0;
    virtual void on_tick(uint64_t now_us) = 0; // control thread, <= 100 ms period
    virtual void on_disconnected() = 0;
};

struct NetConfig {
    uint16_t video_port = 27183;
    uint16_t control_port = 27184;
    int retry_ms = 200;
    // Optional: incremented for every received VIDEO_AU (Stats::recv), including AUs the decoder
    // later drops while waiting for a keyframe.
    std::atomic<uint32_t> *recv_counter = nullptr;
};

// Owns a supervisor thread: connect video, connect control, on_connected(), run the control reader
// on a second thread and the video reader inline. Any error/EOF tears both sockets down and
// reconnects after retry_ms.
class NetReader : public ControlTx {
  public:
    NetReader(AuPool &pool, AuQueue &queue, Event &au_ready, NetCallbacks &cb, NetConfig cfg);
    ~NetReader() override;
    NetReader(const NetReader &) = delete;
    NetReader &operator=(const NetReader &) = delete;

    void start();
    void stop(); // idempotent, joins
    bool send(uint8_t type, std::span<const uint8_t> payload) override;

    std::atomic<uint64_t> aus_received{0};
    std::atomic<uint64_t> seq_gaps{0};

  private:
    void run();
    int connect_to(uint16_t port);
    void sleep_retry();
    void control_loop(int fd);
    void video_loop(int fd);
    void shutdown_both();

    AuPool &pool_;
    AuQueue &queue_;
    Event &au_ready_;
    NetCallbacks &cb_;
    NetConfig cfg_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex wait_mu_; // retry sleep
    std::condition_variable wait_cv_;

    std::mutex fd_mu_; // guards vfd_/cfd_ for shutdown vs close
    int vfd_ = -1;
    int cfd_ = -1;

    std::mutex send_mu_; // guards tx_fd_ and tx_seq_
    int tx_fd_ = -1;
    uint32_t tx_seq_ = 0;

    std::unique_ptr<uint8_t[]> video_scratch_;
    std::unique_ptr<uint8_t[]> control_scratch_;
};

} // namespace maya::client
