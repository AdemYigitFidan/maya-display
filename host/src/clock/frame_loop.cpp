#include "frame_loop.hpp"

#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <xcb/damage.h>
#include <xcb/randr.h>
#include <xf86drm.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

#include "clock.hpp"
#include "log.hpp"
#include "vblank_util.hpp"

namespace maya {

namespace {
constexpr uint64_t kTagXcb = 1, kTagDrm = 2, kTagWake = 3, kTagTimer = 4, kTagWatchdog = 5;
constexpr uint64_t kWatchdogTickUs = VblankWatchdog::kTimeoutUs;

// Unique, never-reused request tokens (passed as the drmWaitVBlank signal). The kernel returns the
// token with the event: only the live one counts, and a token is never dereferenced, so an event
// of an abandoned request or of a destroyed older FrameLoop cannot touch freed memory.
std::atomic<uint64_t> g_next_token{1};
// FrameLoop currently inside drmHandleEvent on this thread.
thread_local FrameLoop *g_cur_loop = nullptr;

struct FreeDeleter {
    void operator()(void *p) const { std::free(p); }
};

Result<void> add_epoll(int ep, int fd, uint64_t tag) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.u64 = tag;
    if (::epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
        int e = errno;
        return Err(e, std::string("epoll_ctl ADD failed: ") + std::strerror(e));
    }
    return Ok();
}
} // namespace

FrameLoop::FrameLoop(DrmDevice &dev, KmsPlaneCapture &capture, xcb_connection_t *conn,
                     const KmsPath &path, FrameLoopOptions opts, FrameLoopCallbacks cbs)
    : dev_(dev), capture_(capture), conn_(conn), path_(path), opts_(opts), cbs_(std::move(cbs)),
      pacer_(opts.refine_after_us) {}

Result<std::unique_ptr<FrameLoop>> FrameLoop::create(DrmDevice &dev, KmsPlaneCapture &capture,
                                                     xcb_connection_t *events_conn,
                                                     const KmsPath &path, FrameLoopOptions opts,
                                                     FrameLoopCallbacks cbs) {
    if (!events_conn || xcb_connection_has_error(events_conn))
        return Err(EPIPE, "FrameLoop: invalid xcb events connection");
    if (!cbs.on_frame)
        return Err(EINVAL, "FrameLoop: on_frame callback is required");
    std::unique_ptr<FrameLoop> fl(
        new FrameLoop(dev, capture, events_conn, path, opts, std::move(cbs)));
    auto r = fl->init();
    if (!r)
        return r.error();
    return fl;
}

Result<void> FrameLoop::init() {
    uint64_t cap = 0;
    drm_monotonic_ = drmGetCap(dev_.fd(), DRM_CAP_TIMESTAMP_MONOTONIC, &cap) == 0 && cap == 1;

    const xcb_setup_t *setup = xcb_get_setup(conn_);
    xcb_window_t root = xcb_setup_roots_iterator(setup).data->root;

    // XDamage
    const xcb_query_extension_reply_t *dext = xcb_get_extension_data(conn_, &xcb_damage_id);
    if (!dext || !dext->present)
        return Err(ENOTSUP, "X server has no DAMAGE extension");
    damage_event_ = dext->first_event;
    std::unique_ptr<xcb_damage_query_version_reply_t, FreeDeleter> dv(
        xcb_damage_query_version_reply(conn_, xcb_damage_query_version(conn_, 1, 1), nullptr));
    if (!dv)
        return Err(ENOTSUP, "xcb_damage_query_version failed");
    damage_ = xcb_generate_id(conn_);
    xcb_void_cookie_t dc =
        xcb_damage_create_checked(conn_, damage_, root, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
    if (std::unique_ptr<xcb_generic_error_t, FreeDeleter> err{xcb_request_check(conn_, dc)}) {
        damage_ = 0;
        return Err(EIO, "xcb_damage_create failed");
    }

    // RandR events (this connection only listens; VirtualOutput requests use another one).
    const xcb_query_extension_reply_t *rext = xcb_get_extension_data(conn_, &xcb_randr_id);
    if (!rext || !rext->present)
        return Err(ENOTSUP, "X server has no RANDR extension");
    randr_event_ = rext->first_event;
    std::unique_ptr<xcb_randr_query_version_reply_t, FreeDeleter> rv(
        xcb_randr_query_version_reply(conn_, xcb_randr_query_version(conn_, 1, 5), nullptr));
    if (!rv)
        return Err(ENOTSUP, "xcb_randr_query_version failed");
    xcb_randr_select_input(
        conn_, root,
        XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE | XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE |
            XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE | XCB_RANDR_NOTIFY_MASK_OUTPUT_PROPERTY);
    if (xcb_flush(conn_) <= 0 || xcb_connection_has_error(conn_))
        return Err(EPIPE, "xcb connection failed during FrameLoop setup");

    epoll_.reset(::epoll_create1(EPOLL_CLOEXEC));
    wake_fd_.reset(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    timer_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK));
    wd_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK));
    if (!epoll_ || !wake_fd_ || !timer_fd_ || !wd_fd_) {
        int e = errno;
        return Err(e, std::string("epoll/eventfd/timerfd creation failed: ") + std::strerror(e));
    }
    if (auto r = add_epoll(epoll_.get(), xcb_get_file_descriptor(conn_), kTagXcb); !r)
        return r;
    if (auto r = add_epoll(epoll_.get(), dev_.fd(), kTagDrm); !r)
        return r;
    if (auto r = add_epoll(epoll_.get(), wake_fd_.get(), kTagWake); !r)
        return r;
    if (auto r = add_epoll(epoll_.get(), timer_fd_.get(), kTagTimer); !r)
        return r;
    if (auto r = add_epoll(epoll_.get(), wd_fd_.get(), kTagWatchdog); !r)
        return r;
    return Ok();
}

FrameLoop::~FrameLoop() {
    if (started_ && thread_.joinable())
        (void)stop();
    if (damage_ && !xcb_connection_has_error(conn_)) {
        xcb_damage_destroy(conn_, damage_);
        xcb_flush(conn_);
    }
    // epoll_, wake_fd_, timer_fd_ close via UniqueFd.
}

Result<void> FrameLoop::start() {
    if (started_)
        return Err(EBUSY, "FrameLoop already started");
    started_ = true;
    stop_.store(false);
    thread_ = std::thread([this] { thread_main(); });
    return Ok();
}

Result<void> FrameLoop::stop() {
    if (!started_)
        return Ok();
    stop_.store(true);
    uint64_t one = 1;
    (void)!::write(wake_fd_.get(), &one, sizeof one);
    if (std::this_thread::get_id() == thread_.get_id())
        return Ok(); // called from a callback
    if (thread_.joinable())
        thread_.join();
    started_ = false;
    return exit_status_;
}

void FrameLoop::apply_sync(const PacerAction &a) {
    // Loop thread only (called from a callback). Nested on_frame is not allowed,
    // so a capture produced here is deferred until the running callback returns.
    if (a.disarm_vblank)
        disarm_vblank();
    else if (a.arm_vblank)
        want_vblank_ = true;
    if (a.capture) {
        if (in_callback_) {
            deferred_ = a;
        } else {
            (void)apply(a, now_us());
        }
    }
    if (want_vblank_ && !in_callback_)
        (void)arm_vblank();
    note_state();
}

void FrameLoop::set_sender_busy(bool busy) {
    if (started_ && std::this_thread::get_id() == thread_.get_id()) {
        apply_sync(pacer_.on_sender_busy(busy));
        return;
    }
    busy_.store(busy);
    busy_dirty_.store(true);
    uint64_t one = 1;
    (void)!::write(wake_fd_.get(), &one, sizeof one);
}

void FrameLoop::request_idr() {
    if (started_ && std::this_thread::get_id() == thread_.get_id()) {
        apply_sync(pacer_.on_idr_requested());
        return;
    }
    idr_.store(true);
    uint64_t one = 1;
    (void)!::write(wake_fd_.get(), &one, sizeof one);
}

LoopStats FrameLoop::stats() const {
    LoopStats s;
    s.wakeups_total = c_.wakeups_total.load(std::memory_order_relaxed);
    s.wakeups_idle = c_.wakeups_idle.load(std::memory_order_relaxed);
    s.vblanks = c_.vblanks.load(std::memory_order_relaxed);
    s.fb_changes = c_.fb_changes.load(std::memory_order_relaxed);
    s.fb_unique = c_.fb_unique.load(std::memory_order_relaxed);
    s.frames_captured = c_.frames_captured.load(std::memory_order_relaxed);
    s.damage_events = c_.damage_events.load(std::memory_order_relaxed);
    s.capture_errors = c_.capture_errors.load(std::memory_order_relaxed);
    s.vblank_timeouts = c_.vblank_timeouts.load(std::memory_order_relaxed);
    s.randr_events = c_.randr_events.load(std::memory_order_relaxed);
    s.damage_filtered = c_.damage_filtered.load(std::memory_order_relaxed);
    s.drm_wakeups = c_.drm_wakeups.load(std::memory_order_relaxed);
    s.vblank_arms = c_.vblank_arms.load(std::memory_order_relaxed);
    s.vblank_arm_skips = c_.vblank_arm_skips.load(std::memory_order_relaxed);
    s.vblank_retries = c_.vblank_retries.load(std::memory_order_relaxed);
    s.vblank_arm_failures = c_.vblank_arm_failures.load(std::memory_order_relaxed);
    s.vblank_stale = c_.vblank_stale.load(std::memory_order_relaxed);
    s.retry_timer_fires = c_.retry_timer_fires.load(std::memory_order_relaxed);
    const uint32_t f = flags_.load(std::memory_order_relaxed);
    s.pacer_active = f & kFlagActive;
    s.sender_busy = f & kFlagBusy;
    s.pacer_dirty = f & kFlagDirty;
    s.pacer_pending_idr = f & kFlagPendingIdr;
    s.want_vblank = f & kFlagWantVblank;
    s.vblank_pending = f & kFlagVblankPending;
    return s;
}

void FrameLoop::apply_realtime() {
    if (!opts_.realtime)
        return;
    sched_param sp{};
    sp.sched_priority = 10;
    int rc = ::pthread_setschedparam(::pthread_self(), SCHED_FIFO, &sp);
    if (rc == 0) {
        MAYA_LOG(LogLevel::Info, "frame_loop", "capture thread running SCHED_FIFO prio 10");
        return;
    }
    if (rc == EPERM) {
        if (::setpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)), -10) == 0) {
            MAYA_LOG(LogLevel::Info, "frame_loop",
                     "SCHED_FIFO denied (EPERM); capture thread nice -10 instead");
            return;
        }
    }
    MAYA_LOG(LogLevel::Warn, "frame_loop",
             "could not raise capture thread priority (FIFO rc=%d); running at default", rc);
}

void FrameLoop::publish_flags() {
    uint32_t f = 0;
    if (pacer_.state() == PacerState::Active)
        f |= kFlagActive;
    if (pacer_.busy())
        f |= kFlagBusy;
    if (pacer_.dirty())
        f |= kFlagDirty;
    if (pacer_.pending_idr())
        f |= kFlagPendingIdr;
    if (want_vblank_)
        f |= kFlagWantVblank;
    if (vblank_pending_)
        f |= kFlagVblankPending;
    flags_.store(f, std::memory_order_relaxed);
}

// One-shot diagnostic on the loop thread (cold path): does the resolved pipe deliver vblanks at
// all? A blocking relative-1 wait returns after ~1 frame on a live pipe; a dead/wrong pipe
// errors out or times out (kernel EBUSY after ~1 s).
void FrameLoop::probe_vblank() {
    uint32_t seq[2] = {0, 0};
    uint64_t el[2] = {0, 0};
    int rcs[2] = {-1, -1}, errs[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        drmVBlank vbl{};
        vbl.request.type = static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE |
                                                         vblank_type_flags(path_.crtc_index));
        vbl.request.sequence = 1;
        const uint64_t t0 = now_us();
        rcs[i] = drmWaitVBlank(dev_.fd(), &vbl);
        errs[i] = rcs[i] == 0 ? 0 : (rcs[i] == -1 ? errno : -rcs[i]);
        seq[i] = rcs[i] == 0 ? vbl.reply.sequence : 0u;
        el[i] = now_us() - t0;
        if (rcs[i] != 0)
            break;
    }
    MAYA_LOG(LogLevel::Info, "frame_loop",
             "vblank probe: crtc_id=%u crtc_index=%u | #1 rc=%d errno=%d seq=%u elapsed_us=%llu | "
             "#2 rc=%d errno=%d seq=%u elapsed_us=%llu seq_delta=%u",
             path_.crtc_id, path_.crtc_index, rcs[0], errs[0], seq[0],
             static_cast<unsigned long long>(el[0]), rcs[1], errs[1], seq[1],
             static_cast<unsigned long long>(el[1]), seq[1] - seq[0]);
}

void FrameLoop::thread_main() {
    apply_realtime();
    probe_vblank();
    exit_status_ = run();
    if (!exit_status_) {
        MAYA_LOG(LogLevel::Error, "frame_loop", "loop exited: %s (%d)",
                 exit_status_.error().message.c_str(), exit_status_.error().code);
    }
    if (should_report_exit(exit_status_, stop_.load()) && opts_.on_exit)
        opts_.on_exit(exit_status_.error());
}

Result<void> FrameLoop::arm_vblank() {
    auto r = arm_vblank_impl();
    publish_flags();
    return r;
}

Result<void> FrameLoop::arm_vblank_impl() {
    if (vblank_pending_) {
        c_.vblank_arm_skips.fetch_add(1, std::memory_order_relaxed);
        if (arm_dbg_throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log)
            MAYA_LOG(LogLevel::Debug, "frame_loop",
                     "arm_vblank skipped: request already in flight (%llu more suppressed)",
                     static_cast<unsigned long long>(arm_dbg_throttle_.suppressed()));
        ensure_watchdog_timer();
        return Ok(); // one in-flight request at a time
    }
    uint64_t now = now_us();
    if (retry_start_us_ == 0)
        retry_start_us_ = now;
    drmVBlank vbl{};
    vbl.request.type = static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE | DRM_VBLANK_EVENT |
                                                     vblank_type_flags(path_.crtc_index));
    vbl.request.sequence = 1;
    const uint64_t token = g_next_token.fetch_add(1, std::memory_order_relaxed);
    vbl.request.signal = static_cast<unsigned long>(token);
    int rc = drmWaitVBlank(dev_.fd(), &vbl);
    if (rc == 0) {
        vblank_pending_ = true;
        live_token_ = token;
        wd_.on_armed(now);
        ensure_watchdog_timer();
        retry_start_us_ = 0;
        c_.vblank_arms.fetch_add(1, std::memory_order_relaxed);
        return Ok();
    }
    int e = (rc == -1) ? errno : -rc;
    auto delay = vblank_retry_delay_us(e, now - retry_start_us_);
    if (!delay) {
        c_.vblank_arm_failures.fetch_add(1, std::memory_order_relaxed);
        MAYA_LOG(LogLevel::Debug, "frame_loop", "drmWaitVBlank failed: %s (%d) crtc_index=%u",
                 std::strerror(e), e, path_.crtc_index);
        return Err(e == EBUSY ? ETIMEDOUT : e, std::string("drmWaitVBlank failed: ") +
                                                   std::strerror(e) +
                                                   (e == EBUSY ? " (still busy after 2 s)" : ""));
    }
    c_.vblank_retries.fetch_add(1, std::memory_order_relaxed);
    MAYA_LOG(LogLevel::Debug, "frame_loop", "drmWaitVBlank EBUSY; retry in %llu us",
             static_cast<unsigned long long>(*delay));
    itimerspec its{};
    its.it_value.tv_sec = static_cast<time_t>(*delay / 1'000'000);
    its.it_value.tv_nsec = static_cast<long>((*delay % 1'000'000) * 1000);
    if (::timerfd_settime(timer_fd_.get(), 0, &its, nullptr) < 0) {
        int te = errno;
        return Err(te, std::string("timerfd_settime failed: ") + std::strerror(te));
    }
    return Ok();
}

void FrameLoop::ensure_watchdog_timer() {
    if (wd_running_)
        return;
    itimerspec its{};
    its.it_value.tv_sec = static_cast<time_t>(kWatchdogTickUs / 1'000'000);
    its.it_value.tv_nsec = static_cast<long>((kWatchdogTickUs % 1'000'000) * 1000);
    its.it_interval = its.it_value;
    if (::timerfd_settime(wd_fd_.get(), 0, &its, nullptr) == 0)
        wd_running_ = true;
}

void FrameLoop::disarm_vblank() {
    // An in-flight kernel request cannot be cancelled; want_vblank_=false makes
    // the loop drop its event. Only the retry timer is cancelled here.
    want_vblank_ = false;
    retry_start_us_ = 0;
    itimerspec off{};
    (void)::timerfd_settime(timer_fd_.get(), 0, &off, nullptr);
    if (wd_running_) {
        (void)::timerfd_settime(wd_fd_.get(), 0, &off, nullptr);
        wd_running_ = false;
    }
    publish_flags();
}

void FrameLoop::log_failure(LogThrottle &th, const char *what, const Error &e) {
    if (th.on_failure(now_us()) == LogThrottle::Verdict::Log) {
        MAYA_LOG(LogLevel::Warn, "frame_loop", "%s: %s (%d) (%llu more suppressed)", what,
                 e.message.c_str(), e.code, static_cast<unsigned long long>(th.suppressed()));
    }
}

void FrameLoop::note_success(LogThrottle &th, const char *what) {
    if (th.on_success())
        MAYA_LOG(LogLevel::Info, "frame_loop", "%s recovered (%llu failures suppressed)", what,
                 static_cast<unsigned long long>(th.suppressed()));
}

void FrameLoop::note_state() {
    PacerState s = pacer_.state();
    state_.store(s, std::memory_order_relaxed);
    publish_flags();
    if (s != last_state_) {
        last_state_ = s;
        if (cbs_.on_state_change)
            cbs_.on_state_change(s);
    }
}

Result<void> FrameLoop::apply(const PacerAction &first, uint64_t t_us) {
    // Iterative (not recursive): a request_idr()/set_sender_busy() issued from inside
    // on_frame defers a capture that runs on the next iteration, so a consumer that
    // requests an IDR on every frame cannot deepen the stack.
    PacerAction a = first;
    for (;;) {
        bool failed = false;
        if (a.capture) {
            auto f = capture_.capture_current(t_us);
            if (f) {
                c_.frames_captured.fetch_add(1, std::memory_order_relaxed);
                note_success(capture_throttle_, "capture");
                frame_this_wake_ = true;
                last_captured_fb_ = f.value().fb_id;
                in_callback_ = true;
                cbs_.on_frame(f.value(), *a.capture, a.force_idr);
                in_callback_ = false;
            } else {
                c_.capture_errors.fetch_add(1, std::memory_order_relaxed);
                log_failure(capture_throttle_, "capture failed", f.error());
                failed = true;
            }
        }
        if (a.disarm_vblank) {
            disarm_vblank();
        } else if (a.arm_vblank) {
            want_vblank_ = true;
        }
        if (failed) {
            // Give the consumed IDR/refinement request back to the pacer; it may
            // re-activate from Idle, in which case vblank delivery is wanted again.
            PacerAction r = pacer_.on_capture_failed(*a.capture, a.force_idr, t_us);
            if (r.arm_vblank)
                want_vblank_ = true;
        }
        note_state();
        // A set_sender_busy()/request_idr() made from inside on_frame may have
        // produced a capture; run it now that the callback has returned.
        if (deferred_ && !in_callback_) {
            a = *deferred_;
            deferred_.reset();
            continue;
        }
        return Ok();
    }
}

void FrameLoop::track_fb(uint32_t fb) {
    for (size_t i = 0; i < fb_set_n_; ++i)
        if (fb_set_[i] == fb)
            return;
    if (fb_set_n_ < kMaxTrackedFbs) {
        fb_set_[fb_set_n_++] = fb;
        c_.fb_unique.fetch_add(1, std::memory_order_relaxed);
    }
}

void FrameLoop::page_flip_cb(int, unsigned, unsigned, unsigned, void *) {
    if (g_cur_loop)
        g_cur_loop->drm_event_seen_ = true;
}

void FrameLoop::vblank_cb(int, unsigned, unsigned sec, unsigned usec, void *user) {
    FrameLoop *self = g_cur_loop;
    if (!self)
        return;
    self->drm_event_seen_ = true;
    if (self->live_token_ == 0 || reinterpret_cast<uintptr_t>(user) != self->live_token_) {
        ++self->stale_seen_; // abandoned request (watchdog/RandR re-arm) or an older loop's event
        return;
    }
    self->live_token_ = 0;
    self->got_vblank_ = true;
    self->got_vblank_t_ =
        self->drm_monotonic_ ? static_cast<uint64_t>(sec) * 1'000'000u + usec : now_us();
}

Result<void> FrameLoop::handle_drm() {
    c_.drm_wakeups.fetch_add(1, std::memory_order_relaxed);
    drmEventContext ctx{};
    ctx.version = 2;
    ctx.vblank_handler = &FrameLoop::vblank_cb;
    // Only vblank events are requested today; the page-flip handler just makes
    // any other event count as progress for the empty-wake guard.
    ctx.page_flip_handler = &FrameLoop::page_flip_cb;
    got_vblank_ = false;
    drm_event_seen_ = false;
    stale_seen_ = 0;
    g_cur_loop = this;
    const int hr = drmHandleEvent(dev_.fd(), &ctx);
    g_cur_loop = nullptr;
    if (stale_seen_)
        c_.vblank_stale.fetch_add(stale_seen_, std::memory_order_relaxed);
    if (hr < 0) {
        int e = errno;
        if (e != EAGAIN && e != EINTR)
            return Err(e, std::string("drmHandleEvent failed: ") + std::strerror(e));
    }
    if (drm_event_seen_)
        empty_drm_wakes_ = 0;
    if (!got_vblank_) {
        if (!drm_event_seen_ && ++empty_drm_wakes_ >= 8)
            return Err(ENODEV, "DRM fd readable but no events");
        return Ok();
    }
    vblank_pending_ = false;
    wd_.on_event();
    publish_flags();
    if (!want_vblank_) {
        c_.vblank_stale.fetch_add(1, std::memory_order_relaxed);
        return Ok(); // stale event after disarm
    }
    return handle_vblank(got_vblank_t_);
}

Result<void> FrameLoop::handle_vblank(uint64_t t_us) {
    c_.vblanks.fetch_add(1, std::memory_order_relaxed);
    bool fb_changed = false;
    auto fb = capture_.peek_fb_id();
    if (fb) {
        uint32_t id = fb.value();
        if (id != seen_fb_) {
            seen_fb_ = id;
            c_.fb_changes.fetch_add(1, std::memory_order_relaxed);
        }
        track_fb(id);
        note_success(peek_throttle_, "peek_fb_id");
        fb_changed = id != last_captured_fb_;
    } else {
        c_.capture_errors.fetch_add(1, std::memory_order_relaxed);
        log_failure(peek_throttle_, "peek_fb_id failed", fb.error());
    }
    PacerAction a = pacer_.on_vblank(t_us, fb_changed);
    if (auto r = apply(a, t_us); !r)
        return r;
    // Re-arm only after the pacer decided, and never after a disarm.
    if (want_vblank_)
        return arm_vblank();
    return Ok();
}

bool FrameLoop::intersects_output(int x, int y, unsigned w, unsigned h) const {
    const Rect &r = opts_.output_rect;
    if (r.w == 0 && r.h == 0)
        return true;
    long long ax0 = x, ay0 = y, ax1 = ax0 + w, ay1 = ay0 + h;
    long long bx0 = r.x, by0 = r.y, bx1 = bx0 + r.w, by1 = by0 + r.h;
    return ax0 < bx1 && bx0 < ax1 && ay0 < by1 && by0 < ay1;
}

Result<void> FrameLoop::handle_xcb() {
    bool flush = false;
    while (std::unique_ptr<xcb_generic_event_t, FreeDeleter> ev{xcb_poll_for_event(conn_)}) {
        uint8_t type = ev->response_type & 0x7f;
        if (type == damage_event_ + XCB_DAMAGE_NOTIFY) {
            auto *d = reinterpret_cast<xcb_damage_notify_event_t *>(ev.get());
            // R1: subtract immediately on every event so the next repaint reports again.
            xcb_damage_subtract(conn_, damage_, XCB_NONE, XCB_NONE);
            flush = true;
            if (intersects_output(d->area.x, d->area.y, d->area.width, d->area.height)) {
                c_.damage_events.fetch_add(1, std::memory_order_relaxed);
                uint64_t t = now_us();
                if (auto r = apply(pacer_.on_damage(t), t); !r)
                    return r;
                if (want_vblank_)
                    if (auto r = arm_vblank(); !r)
                        return r;
            } else {
                c_.damage_filtered.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (type == randr_event_ || type == randr_event_ + 1) {
            // Events about other outputs must not invalidate the capture cache.
            if (opts_.randr_filter && !opts_.randr_filter(*ev))
                continue;
            capture_.invalidate();
            last_captured_fb_ = 0;
            c_.randr_events.fetch_add(1, std::memory_order_relaxed);
            // A modeset/DPMS change may have dropped the pending vblank event: abandon it and
            // arm a fresh one (a late event of the old request is counted as stale).
            const bool rearm = want_vblank_ && vblank_pending_;
            MAYA_LOG(LogLevel::Info, "frame_loop",
                     "relevant RandR event (type %u): capture invalidated, crtc_index=%u%s",
                     static_cast<unsigned>(type), path_.crtc_index,
                     rearm ? ", pending vblank abandoned and re-armed" : "");
            if (rearm) {
                vblank_pending_ = false;
                live_token_ = 0;
                wd_.on_abandoned();
                if (auto r = arm_vblank(); !r)
                    return r;
            }
            if (cbs_.on_randr_event)
                cbs_.on_randr_event(*ev);
        }
    }
    if (flush)
        xcb_flush(conn_);
    if (xcb_connection_has_error(conn_))
        return Err(EPIPE, "xcb connection lost");
    return Ok();
}

Result<void> FrameLoop::handle_wakeup_fd() {
    uint64_t v;
    (void)!::read(wake_fd_.get(), &v, sizeof v);
    if (stop_.load())
        return Ok();
    uint64_t t = now_us();
    if (busy_dirty_.exchange(false)) {
        if (auto r = apply(pacer_.on_sender_busy(busy_.load()), t); !r)
            return r;
        if (want_vblank_)
            if (auto r = arm_vblank(); !r)
                return r;
    }
    if (idr_.exchange(false)) {
        if (auto r = apply(pacer_.on_idr_requested(), t); !r)
            return r;
        if (want_vblank_)
            if (auto r = arm_vblank(); !r)
                return r;
    }
    return Ok();
}

Result<void> FrameLoop::handle_retry_timer() {
    uint64_t v;
    (void)!::read(timer_fd_.get(), &v, sizeof v);
    c_.retry_timer_fires.fetch_add(1, std::memory_order_relaxed);
    if (!want_vblank_)
        return Ok();
    return arm_vblank();
}

Result<void> FrameLoop::handle_watchdog_timer() {
    uint64_t v;
    (void)!::read(wd_fd_.get(), &v, sizeof v);
    if (!want_vblank_ || !vblank_pending_)
        return Ok();
    switch (wd_.check(now_us())) {
    case VblankWatchdog::Action::None:
        return Ok();
    case VblankWatchdog::Action::Fail:
        c_.vblank_timeouts.fetch_add(1, std::memory_order_relaxed);
        return Err(ETIMEDOUT, "vblank events not delivered (" +
                                  std::to_string(VblankWatchdog::kMaxConsecutive) +
                                  " consecutive timeouts)");
    case VblankWatchdog::Action::Rearm:
        break;
    }
    c_.vblank_timeouts.fetch_add(1, std::memory_order_relaxed);
    if (wd_throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log)
        MAYA_LOG(LogLevel::Warn, "frame_loop",
                 "vblank event pending > %llu ms: treating it as lost and re-arming "
                 "(consecutive=%u, %llu more suppressed)",
                 static_cast<unsigned long long>(VblankWatchdog::kTimeoutUs / 1000),
                 wd_.consecutive(), static_cast<unsigned long long>(wd_throttle_.suppressed()));
    vblank_pending_ = false;
    live_token_ = 0;
    return arm_vblank();
}

Result<void> FrameLoop::run() {
    epoll_event evs[8];
    // DamageNotify events may already sit in xcb's internal queue (read while
    // init() waited for replies); epoll on the socket would never fire for them.
    if (auto r = handle_xcb(); !r)
        return r;
    while (!stop_.load()) {
        int n = ::epoll_wait(epoll_.get(), evs, 8, -1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            return Err(e, std::string("epoll_wait failed: ") + std::strerror(e));
        }
        c_.wakeups_total.fetch_add(1, std::memory_order_relaxed);
        PacerState before = pacer_.state();
        frame_this_wake_ = false;
        // Two passes: wake (busy/IDR requests) first so a DRM event in the same
        // batch already sees the new sender state.
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < n; ++i) {
                uint64_t tag = evs[i].data.u64;
                if ((tag == kTagWake) != (pass == 0))
                    continue;
                if (tag == kTagXcb && (evs[i].events & (EPOLLHUP | EPOLLERR)))
                    return Err(EPIPE, "xcb connection hung up");
                if (tag == kTagDrm && (evs[i].events & (EPOLLHUP | EPOLLERR)))
                    return Err(ENODEV, "DRM fd hung up");
                Result<void> r = Ok();
                switch (tag) {
                case kTagXcb:
                    r = handle_xcb();
                    break;
                case kTagDrm:
                    r = handle_drm();
                    break;
                case kTagWake:
                    r = handle_wakeup_fd();
                    break;
                case kTagTimer:
                    r = handle_retry_timer();
                    break;
                case kTagWatchdog:
                    r = handle_watchdog_timer();
                    break;
                default:
                    break;
                }
                if (!r)
                    return r;
            }
        if (stop_.load())
            break;
        if (before == PacerState::Idle && pacer_.state() == PacerState::Idle && !frame_this_wake_)
            c_.wakeups_idle.fetch_add(1, std::memory_order_relaxed);
    }
    return Ok();
}

} // namespace maya
