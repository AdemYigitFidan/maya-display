#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "adb_client.hpp"
#include "config.hpp"
#include "control_channel.hpp"
#include "encoder.hpp"
#include "frame_loop.hpp"
#include "maya_proto.h"
#include "randr.hpp"
#include "rate_controller.hpp"
#include "result.hpp"
#include "session_state.hpp"
#include "session_wiring.hpp"
#include "stats_csv.hpp"
#include "stream_server.hpp"
#include "unique_fd.hpp"

namespace maya {

struct SessionOptions {
    Config cfg;
    bool no_adb = false; // skip AdbClient entirely: clients connect to the ports by themselves
    std::optional<LinkClass> link_override;
    std::string sysfs_usb_dir = "/sys/bus/usb/devices";
};

// Totals over all client connections of one run(); logged as the exit summary line.
struct SessionSummary {
    uint64_t frames = 0, bytes = 0, write_errors = 0;
    uint64_t rejected_oversize = 0, rejected_busy = 0, rejected_no_client = 0;
    uint32_t avg_write_us = 0, max_write_us = 0;
    int64_t clock_offset_us = 0; // of the last connection that had a valid clock
    std::string csv_path;
};

// The daemon's session loop. run() is one explicit event loop on the CALLING thread, driven by
// SessionFsm; every other thread (control channel, RandR worker, video sender, signal handler)
// only posts events / wakes the eventfd, never touches session state:
//   WaitDevice -> Reverse -> WaitClient -> Handshake -> Streaming -> Teardown -> (back | Stopped)
// A fresh ControlChannel, VideoSender, CursorTracker, FrameMetaRing and StreamPipeline exist per
// client connection (Conn); the hardware handles (Hw) live for the whole run().
//
// Destruction order (members are destroyed bottom-up; run() also tears everything down
// explicitly, so this is the safety net for early exits):
//   conn_  (stream -> cursor -> control -> sender -> meta ring; stream stop() joins the capture
//           thread before the output is disabled)
//   hw_    (~Hw disables the output if still enabled; then RandrEventWorker -> governor ->
//           VaContext -> VirtualOutput -> DrmDevice -> X connections)
//   csv_   (drains and closes the file)
//   loop_mu_/active_loop_ (outlive the sender/control threads joined above), adb_, server_
//   (listeners), event queue, eventfd.
// The cursor tracker is stopped FIRST in teardown (before the stream), see teardown_conn().
class Session {
  public:
    // Binds both listeners immediately (port 0 = ephemeral) so that failures surface early and
    // tests can read the ports before run().
    static Result<std::unique_ptr<Session>> create(SessionOptions opts);
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // 0 = clean shutdown (stop requested), 1 = fatal runtime error. On `stop` the client gets
    // BYE(NORMAL) and everything is torn down in order. Poll granularity is <= 200 ms even
    // without wake(); wake() makes it immediate.
    int run(const std::atomic<bool> &stop);

    // Thread- and async-signal-safe: wakes run() (eventfd write).
    void wake() noexcept;
    int wake_fd() const { return evfd_.get(); }
    uint16_t port(Channel c) const { return server_->port(c); }
    // Valid after run() returned.
    const SessionSummary &summary() const { return summary_; }

  private:
    struct Event {
        enum class Kind { Hello, ClientGone, Bye, ModeChanged, LoopDied } kind;
        uint64_t gen = 0;       // connection generation; stale events are ignored
        uint64_t stream_id = 0; // LoopDied: which StreamPipeline build of that connection
        MayaHello hello{};
        Mode mode{};
    };
    struct Hw;
    struct Conn;

    Session(SessionOptions opts, std::unique_ptr<StreamServer> server, UniqueFd evfd);

    // --- event plumbing
    void post(Event e);
    std::optional<Event> pop_event(); // one at a time: see process_events()
    void discard_events();
    void pump(int timeout_ms);
    bool should_stop(const std::atomic<bool> &stop);

    // --- per-state steps (each returns after at most ~200 ms)
    void step_wait_device();
    void step_reverse();
    void step_wait_client();
    void step_handshake();
    void step_streaming();
    void step_teardown();
    void handle_handshake_event(const Event &e);
    void handle_streaming_event(const Event &e);
    void on_loop_died(const Event &e);
    void schedule_restart();
    void try_restart();

    // --- helpers
    Result<void> init_hw();
    void poll_device();
    void maintain_reverse();
    void take_clients();
    void begin_handshake();
    bool start_stream();
    bool wait_vblank_live(uint64_t timeout_us);
    bool rebuild_stream(const Mode &m);
    void drop_stream(const char *stats_tag); // null = do not log the stream counters
    Result<void> build_stream(const Mode &m);
    void on_encoded(const EncodedFrame &f, uint64_t t_capture_us, uint8_t qp, uint32_t bytes);
    void on_mode_changed(const Mode &m);
    void fail_stream(uint32_t bye_reason, const char *why);
    void reject_hello(uint32_t bye_reason, const char *why);
    void request_idr_from_other_thread();
    void teardown_conn();
    void finish();
    void log_health(const char *tag) const;
    void log_stream_stats(const char *tag);

    SessionOptions opts_;
    SessionFsm fsm_;
    UniqueFd evfd_;
    std::mutex ev_mu_;
    std::deque<Event> events_;
    std::unique_ptr<StreamServer> server_;
    std::unique_ptr<AdbClient> adb_; // null in no_adb mode
    std::unique_ptr<StatsCsvWriter> csv_;
    // Guards active_loop_ (used by the sender and control threads). Declared BEFORE hw_/conn_ so
    // it outlives them: those threads are joined while conn_ is destroyed.
    std::mutex loop_mu_;
    FrameLoop *active_loop_ = nullptr;
    std::unique_ptr<Hw> hw_;
    std::unique_ptr<Conn> conn_;

    // Session-thread state.
    LinkClass link_;
    AdbDevice device_;
    bool adb_server_ok_ = false;
    bool reversed_ = false;
    std::string last_hint_;
    uint64_t next_device_poll_us_ = 0, next_reverse_check_us_ = 0;
    UniqueFd video_fd_, control_fd_;
    uint64_t first_conn_us_ = 0, hello_deadline_us_ = 0;
    uint64_t gen_ = 0;
    uint32_t session_counter_ = 0;
    std::optional<uint32_t> bye_reason_;
    bool fatal_ = false;
    SessionSummary summary_;
    uint64_t write_us_sum_ = 0; // avg_write_us weighted by frames
    uint64_t next_health_us_ = 0;
    StreamBackoff backoff_; // outlives the connections: the failing tablet reconnects
    const std::atomic<bool> *stop_flag_ = nullptr; // run()'s stop flag (settle wait polls it)
};

} // namespace maya
