#pragma once
#include <xcb/xcb.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

#include "drm_device.hpp"
#include "frame_pacer.hpp"
#include "kms_plane_capture.hpp"
#include "log_throttle.hpp"
#include "result.hpp"
#include "unique_fd.hpp"
#include "vblank_util.hpp"

namespace maya {

struct LoopStats {
    uint64_t wakeups_total = 0; // every epoll_wait return
    uint64_t wakeups_idle = 0;  // woke while Idle, stayed Idle, produced no frame
    uint64_t vblanks = 0;
    uint64_t fb_changes = 0; // vblanks whose FB_ID differed from the previous vblank's
    uint64_t fb_unique = 0;  // distinct FB_IDs seen, cumulative since loop start (saturates at
                             // kMaxTrackedFbs); do not subtract snapshots
    uint64_t frames_captured = 0;
    uint64_t damage_events = 0; // XDamage events intersecting output_rect
    uint64_t capture_errors = 0;
    // Diagnostics (health line). Counters are cumulative; the bools are a snapshot.
    uint64_t damage_filtered = 0;     // XDamage events outside output_rect (ignored)
    uint64_t drm_wakeups = 0;         // handle_drm() calls (DRM fd readable)
    uint64_t vblank_arms = 0;         // drmWaitVBlank requests accepted by the kernel
    uint64_t vblank_arm_skips = 0;    // arm_vblank() while a request was already in flight
    uint64_t vblank_retries = 0;      // EBUSY -> retry timer scheduled
    uint64_t vblank_arm_failures = 0; // drmWaitVBlank hard failures (the loop exits)
    uint64_t vblank_stale = 0;        // vblank events dropped because want_vblank_ was false
    uint64_t vblank_timeouts = 0;     // pending vblank event declared lost by the watchdog
    uint64_t randr_events = 0;        // relevant RandR events (capture invalidated)
    uint64_t retry_timer_fires = 0;   // retry timer expiries
    bool pacer_active = false;        // pacer state == Active
    bool sender_busy = false;         // pacer's busy flag (K-14 backpressure)
    bool pacer_dirty = false;         // a change is queued behind the busy sender
    bool pacer_pending_idr = false;   // an IDR request is waiting for a capture slot
    bool want_vblank = false;         // loop wants vblank events delivered
    bool vblank_pending = false;      // a drmWaitVBlank event request is in flight
};

struct FrameLoopCallbacks {
    // All callbacks run on the capture thread. on_randr_event must not do
    // blocking X round-trips (post to a RandrEventWorker instead).
    // The frame (fb_id and dmabuf fd) is only valid for the duration of the
    // call: the TearFree buffer is rewritten ~2 flips later, so S07 must submit
    // VPP inside on_frame or dup the fd.
    std::function<void(const CapturedFrame &, FrameKind, bool force_idr)> on_frame;
    std::function<void(PacerState)> on_state_change;
    std::function<void(const xcb_generic_event_t &)> on_randr_event;
};

struct FrameLoopOptions {
    uint64_t refine_after_us = 150000;
    Rect output_rect{}; // desktop-space rect of the virtual output; all-zero = accept all damage
    bool realtime = true;
    // Capture-thread filter for RandR events (pure parse, no X round trips; e.g.
    // VirtualOutput::event_relevant). When set and it returns false the event is
    // ignored: no capture invalidation and no on_randr_event. Unset = all events.
    std::function<bool(const xcb_generic_event_t &)> randr_filter;
    // Fired once on the loop thread when the loop ends ON ITS OWN with an error (vblank timeout,
    // DRM/X hangup, ...), never for a stop() request. Must only post (no join, no stop()).
    std::function<void(const Error &)> on_exit;
};

// True when a loop exit must be reported through FrameLoopOptions::on_exit.
inline bool should_report_exit(const Result<void> &status, bool stop_requested) {
    return !status.ok() && !stop_requested;
}

// Single-threaded epoll loop (own capture thread) driving FramePacer from
// XDamage, DRM vblank events, an eventfd (cross-thread requests) and a
// timerfd (vblank EBUSY retry). Needs real hardware; verified by the hw tests.
// DrmDevice, KmsPlaneCapture and events_conn must outlive the FrameLoop.
// events_conn must be dedicated to events (requests go over another connection).
class FrameLoop {
  public:
    static Result<std::unique_ptr<FrameLoop>> create(DrmDevice &dev, KmsPlaneCapture &capture,
                                                     xcb_connection_t *events_conn,
                                                     const KmsPath &path, FrameLoopOptions opts,
                                                     FrameLoopCallbacks cbs);
    ~FrameLoop();
    FrameLoop(const FrameLoop &) = delete;
    FrameLoop &operator=(const FrameLoop &) = delete;

    Result<void> start();
    // Wakes the loop, joins the thread and returns the loop's exit status
    // (an error if it died on its own, e.g. EPIPE / ETIMEDOUT / ENODEV).
    // Called from inside a callback (loop thread) it only requests the stop and
    // returns Ok(); the loop exits after the callback returns and the thread is
    // joined by a later stop() from another thread or by the destructor.
    Result<void> stop();

    // Thread-safe. From another thread they take effect at the next loop
    // iteration (the wake event is processed before DRM events of the same
    // batch); a consumer must tolerate at most one on_frame after
    // set_sender_busy(true). Called from inside on_frame (loop thread) they are
    // applied synchronously; any capture they trigger runs after on_frame returns.
    void set_sender_busy(bool busy);
    void request_idr();
    LoopStats stats() const;
    PacerState state() const { return state_.load(std::memory_order_relaxed); }

    static constexpr size_t kMaxTrackedFbs = 64;
    // Captures chained from inside one on_frame before the next one waits for a vblank.
    static constexpr unsigned kMaxChainedCaptures = 4;

  private:
    FrameLoop(DrmDevice &dev, KmsPlaneCapture &capture, xcb_connection_t *conn, const KmsPath &path,
              FrameLoopOptions opts, FrameLoopCallbacks cbs);

    Result<void> init();
    Result<void> run();
    void thread_main();
    void apply_realtime();

    Result<void> arm_vblank();
    Result<void> arm_vblank_impl();
    void disarm_vblank();
    void publish_flags();
    Result<void> handle_drm();
    Result<void> handle_vblank(uint64_t t_us);
    Result<void> handle_xcb();
    Result<void> handle_wakeup_fd();
    Result<void> handle_retry_timer();
    Result<void> handle_watchdog_timer();
    void ensure_watchdog_timer();
    Result<void> apply(const PacerAction &a, uint64_t t_us);
    void note_state();
    void apply_sync(const PacerAction &a);
    void log_failure(LogThrottle &th, const char *what, const Error &e);
    void note_success(LogThrottle &th, const char *what);
    static void page_flip_cb(int fd, unsigned seq, unsigned sec, unsigned usec, void *user);
    void track_fb(uint32_t fb);
    bool intersects_output(int x, int y, unsigned w, unsigned h) const;
    static void vblank_cb(int fd, unsigned seq, unsigned sec, unsigned usec, void *user);

    DrmDevice &dev_;
    KmsPlaneCapture &capture_;
    xcb_connection_t *conn_;
    KmsPath path_;
    FrameLoopOptions opts_;
    FrameLoopCallbacks cbs_;
    FramePacer pacer_;

    UniqueFd epoll_, wake_fd_, timer_fd_, wd_fd_;
    uint32_t damage_ = 0; // xcb_damage_damage_t
    uint8_t damage_event_ = 0, randr_event_ = 0;
    bool drm_monotonic_ = false;

    // Loop-thread state.
    bool want_vblank_ = false;      // pacer wants vblank events delivered
    bool vblank_pending_ = false;   // a drmWaitVBlank event request is in flight
    uint64_t live_token_ = 0;       // signal token of the request we still wait for (0 = none)
    unsigned stale_seen_ = 0;       // events of abandoned requests seen by the current handle_drm
    uint32_t armed_target_seq_ = 0; // CRTC sequence the pending request waits for (diagnostics)
    VblankWatchdog wd_;
    uint64_t retry_start_us_ = 0; // first EBUSY of the current retry sequence (0 = none)
    bool got_vblank_ = false;
    uint64_t got_vblank_t_ = 0;
    uint32_t last_captured_fb_ = 0;
    uint32_t seen_fb_ = 0;
    uint32_t fb_set_[kMaxTrackedFbs]{};
    size_t fb_set_n_ = 0;
    PacerState last_state_ = PacerState::Idle;
    bool frame_this_wake_ = false;
    bool in_callback_ = false;
    std::optional<PacerAction> deferred_;
    unsigned empty_drm_wakes_ = 0;
    bool drm_event_seen_ = false;
    LogThrottle capture_throttle_, peek_throttle_, arm_dbg_throttle_;
    PeriodicCount wd_count_;

    // Cross-thread.
    std::atomic<bool> stop_{false}, busy_{false}, busy_dirty_{false}, idr_{false};
    std::atomic<PacerState> state_{PacerState::Idle};
    struct Counters {
        std::atomic<uint64_t> wakeups_total{0}, wakeups_idle{0}, vblanks{0}, fb_changes{0},
            fb_unique{0}, frames_captured{0}, damage_events{0}, capture_errors{0},
            vblank_timeouts{0}, randr_events{0}, damage_filtered{0}, drm_wakeups{0}, vblank_arms{0},
            vblank_arm_skips{0}, vblank_retries{0}, vblank_arm_failures{0}, vblank_stale{0},
            retry_timer_fires{0};
    } c_;
    // Loop-thread snapshot bits for stats() (written by publish_flags()).
    enum FlagBit : uint32_t {
        kFlagActive = 1,
        kFlagBusy = 2,
        kFlagDirty = 4,
        kFlagPendingIdr = 8,
        kFlagWantVblank = 16,
        kFlagVblankPending = 32
    };
    std::atomic<uint32_t> flags_{0};

    std::thread thread_;
    bool started_ = false;
    Result<void> exit_status_ = Ok();
};

} // namespace maya
