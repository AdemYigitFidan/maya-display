#include "session.hpp"

#include <dirent.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <xcb/xcb.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <optional>
#include <string>
#include <utility>

#include "clock.hpp"
#include "cursor_tracker.hpp"
#include "drm_device.hpp"
#include "gpu_clock_boost.hpp"
#include "link_detect.hpp"
#include "log.hpp"
#include "randr_event_worker.hpp"
#include "session_internal.hpp"
#include "session_wiring.hpp"
#include "stream_pipeline.hpp"
#include "va_context.hpp"
#include "vblank_util.hpp"
#include "video_sender.hpp"
#include "virtual_output.hpp"

namespace maya {

namespace {

using namespace session_detail;

struct XcbConn {
    xcb_connection_t *c = nullptr;
    XcbConn() = default;
    XcbConn(const XcbConn &) = delete;
    XcbConn &operator=(const XcbConn &) = delete;
    ~XcbConn() {
        if (c)
            xcb_disconnect(c);
    }
    bool open() {
        int scr = 0;
        c = xcb_connect(nullptr, &scr);
        return c && !xcb_connection_has_error(c);
    }
};

} // namespace

// Hardware handles shared by every connection of one run(). Declaration order = construction
// order; members are destroyed in reverse (the RandR worker before the output it references).
struct Session::Hw {
    XcbConn req, ev; // request/reply connection and the FrameLoop's event connection
    std::unique_ptr<DrmDevice> drm;
    std::unique_ptr<VirtualOutput> out;
    std::unique_ptr<VaContext> va;
    std::unique_ptr<ClockBoostGovernor> gov;
    std::unique_ptr<RandrEventWorker> worker;
    bool enabled = false; // the virtual output is ON (by us)
    ~Hw() {
        if (enabled && out)
            (void)out->disable();
    }
};

// Everything that exists per client connection. Member order matters for the destructor
// (stream -> cursor -> control -> sender -> meta): see session.hpp.
struct Session::Conn {
    uint64_t gen = 0;
    MayaHello hello{};
    Mode mode{};
    bool started = false;
    // Backoff bookkeeping: enable() was tried; the stream failed; the client was already gone when
    // CONFIG was due (not a host failure); when it started.
    bool attempted = false, failed = false, client_left = false, backoff_logged = false;
    uint64_t started_us = 0;
    UniqueFd video_fd; // until attached to the sender
    FrameMetaRing meta;
    std::unique_ptr<VideoSender> sender;
    std::unique_ptr<ControlChannel> control;
    std::unique_ptr<CursorTracker> cursor;
    std::unique_ptr<StreamPipeline> stream;
    // Control-thread state (valid to read once control is stopped).
    uint32_t last_seq = UINT32_MAX;
    uint64_t unmatched = 0;
    // Session-thread state.
    uint64_t stream_id = 0; // bumped per StreamPipeline build; tags LoopDied events
    RestartPolicy restart;
    std::optional<uint64_t> restart_at_us;
    // Capture-thread state.
    IdrRetryGate gate;
    uint32_t next_seq = 0;
    // Shared by the capture and session threads.
    IdrDebt idr_debt;
};

Result<std::unique_ptr<Session>> Session::create(SessionOptions opts) {
    const LinkClass lc = opts.link_override.value_or(LinkClass::Usb2);
    auto srv = StreamServer::create(opts.cfg.video_port, opts.cfg.control_port,
                                    video_sndbuf_bytes(make_rc_config(kRefW, kRefH, lc)));
    if (!srv.ok())
        return srv.error();
    UniqueFd efd(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (!efd)
        return Err(errno, "eventfd failed");
    return std::unique_ptr<Session>(
        new Session(std::move(opts), std::move(srv).value(), std::move(efd)));
}

Session::Session(SessionOptions opts, std::unique_ptr<StreamServer> server, UniqueFd evfd)
    : opts_(std::move(opts)), fsm_(opts_.no_adb), evfd_(std::move(evfd)),
      server_(std::move(server)), link_(opts_.link_override.value_or(LinkClass::Usb2)) {
    if (!opts_.no_adb) {
        AdbOptions ao;
        ao.adb_path = opts_.cfg.adb_path;
        adb_ = std::make_unique<AdbClient>(ao);
    }
}

Session::~Session() = default;

void Session::wake() noexcept {
    const uint64_t one = 1;
    ssize_t r = ::write(evfd_.get(), &one, sizeof one);
    (void)r; // EAGAIN: a wake-up is already pending
}

void Session::post(Event e) {
    {
        std::lock_guard lk(ev_mu_);
        events_.push_back(e);
    }
    wake();
}

std::optional<Session::Event> Session::pop_event() {
    std::lock_guard lk(ev_mu_);
    if (events_.empty())
        return std::nullopt;
    Event e = events_.front();
    events_.pop_front();
    return e;
}

void Session::discard_events() {
    std::lock_guard lk(ev_mu_);
    events_.clear();
}

// Waits for the wake eventfd or a pending connection (StreamServer's epoll fd), then services both.
void Session::pump(int timeout_ms) {
    pollfd fds[2] = {{evfd_.get(), POLLIN, 0}, {server_->poll_fd(), POLLIN, 0}};
    const int pr = ::poll(fds, 2, timeout_ms);
    if (pr < 0 && errno != EINTR) {
        MAYA_LOG(LogLevel::Error, kMod, "poll failed: %s", std::strerror(errno));
        fatal_ = true;
        return;
    }
    if (pr <= 0)
        return;
    if (fds[0].revents & POLLIN) {
        uint64_t d;
        ssize_t r = ::read(evfd_.get(), &d, sizeof d);
        (void)r;
    }
    if (fds[1].revents & POLLIN) {
        if (auto r = server_->poll_once(0); !r.ok()) {
            MAYA_LOG(LogLevel::Error, kMod, "accept failed: %s", r.error().message.c_str());
            fatal_ = true;
        }
    }
}

bool Session::should_stop(const std::atomic<bool> &stop) {
    if ((fatal_ || stop.load(std::memory_order_relaxed)) && !fsm_.stopping()) {
        if (!bye_reason_)
            bye_reason_ = fatal_ ? MAYA_BYE_REASON_INTERNAL : MAYA_BYE_REASON_NORMAL;
        fsm_.on(SEvent::StopRequested);
    }
    return fsm_.stopping();
}

int Session::run(const std::atomic<bool> &stop) {
    if (auto r = init_hw(); !r.ok()) {
        MAYA_LOG(LogLevel::Error, kMod, "hardware init failed: %s", r.error().message.c_str());
        hw_.reset();
        return 1;
    }
    if (!opts_.cfg.stats_dir.empty()) {
        auto w =
            StatsCsvWriter::create(opts_.cfg.stats_dir, static_cast<uint64_t>(::time(nullptr)));
        if (w.ok()) {
            csv_ = std::move(w).value();
            summary_.csv_path = csv_->path();
        } else {
            MAYA_LOG(LogLevel::Warn, kMod, "stats CSV disabled: %s", w.error().message.c_str());
        }
    }
    MAYA_LOG(LogLevel::Info, kMod, "session started (video port %u, control port %u%s)",
             port(Channel::Video), port(Channel::Control), opts_.no_adb ? ", no-adb" : "");

    stop_flag_ = &stop;
    next_health_us_ = now_us() + kHealthPeriodUs;
    while (fsm_.state() != SState::Stopped) {
        should_stop(stop);
        if (now_us() >= next_health_us_) {
            log_health("health");
            log_stream_stats("health");
            next_health_us_ += kHealthPeriodUs;
        }
        switch (fsm_.state()) {
        case SState::WaitDevice:
            step_wait_device();
            break;
        case SState::Reverse:
            step_reverse();
            break;
        case SState::WaitClient:
            step_wait_client();
            break;
        case SState::Handshake:
            step_handshake();
            break;
        case SState::Streaming:
            step_streaming();
            break;
        case SState::Teardown:
            step_teardown();
            break;
        case SState::Stopped:
            break;
        }
    }
    const int rc = fatal_ ? 1 : 0;
    finish();
    return rc;
}

Result<void> Session::init_hw() {
    auto hw = std::make_unique<Hw>();
    if (!hw->req.open() || !hw->ev.open())
        return Err(ECONNREFUSED, "cannot open the X connections (is DISPLAY set?)");
    auto d = DrmDevice::open_amd_with_connector(opts_.cfg.connector);
    if (!d.ok())
        return d.error();
    hw->drm = std::make_unique<DrmDevice>(std::move(d).value());
    auto vo = VirtualOutput::create(opts_.cfg, *hw->drm, hw->req.c);
    if (!vo.ok())
        return vo.error();
    hw->out = std::make_unique<VirtualOutput>(std::move(vo).value());
    // Known starting state: a previous run killed hard may have left the output ON.
    if (hw->out->connected())
        (void)hw->out->disable();
    auto va = VaContext::open(hw->drm->render_node_path());
    if (!va.ok())
        return va.error();
    hw->va = std::make_unique<VaContext>(std::move(va).value());
    hw->gov = std::make_unique<ClockBoostGovernor>(*hw->drm, BoostPolicy::Auto);
    hw->worker = std::make_unique<RandrEventWorker>(*hw->out);
    hw->out->set_mode_change_callback([this](const Mode &m) {
        Event e{Event::Kind::ModeChanged};
        e.mode = m;
        post(e);
    });
    hw_ = std::move(hw);
    return Ok();
}

// ----------------------------------------------------------------------------------- WaitClient

void Session::take_clients() {
    const uint64_t now = now_us();
    if (!video_fd_) {
        if (auto f = server_->take(Channel::Video)) {
            video_fd_ = std::move(*f);
            if (!first_conn_us_)
                first_conn_us_ = now;
            MAYA_LOG(LogLevel::Info, kMod, "video channel connected");
        }
    }
    if (!control_fd_) {
        if (auto f = server_->take(Channel::Control)) {
            control_fd_ = std::move(*f);
            if (!first_conn_us_)
                first_conn_us_ = now;
            MAYA_LOG(LogLevel::Info, kMod, "control channel connected");
        }
    }
}

void Session::step_wait_client() {
    pump(kSliceMs);
    take_clients();
    if (video_fd_ && control_fd_) {
        begin_handshake();
        return;
    }
    if (first_conn_us_ && now_us() - first_conn_us_ >= kSecondChannelTimeoutUs) {
        MAYA_LOG(LogLevel::Warn, kMod,
                 "second channel did not connect within 5 s; dropping the first");
        video_fd_.reset();
        control_fd_.reset();
        server_->release(Channel::Video);
        server_->release(Channel::Control);
        first_conn_us_ = 0;
    }
    maintain_reverse();
}

// ------------------------------------------------------------------------------------ Handshake

void Session::begin_handshake() {
    first_conn_us_ = 0;
    conn_ = std::make_unique<Conn>();
    Conn *c = conn_.get();
    c->gen = ++gen_;
    const uint64_t gen = c->gen;
    c->video_fd = std::move(video_fd_);

    ControlHandlers h;
    h.on_hello = [this, gen](const MayaHello &hello) {
        Event e{Event::Kind::Hello, gen};
        e.hello = hello;
        post(e);
    };
    h.on_request_idr = [this](uint32_t reason) {
        MAYA_LOG(LogLevel::Debug, kMod, "client requested IDR (reason %u)", reason);
        request_idr_from_other_thread();
    };
    h.on_stats = [this, c](const MayaStats &st) {
        if (!csv_ || !c->control)
            return;
        for (const CsvRow &row :
             rows_from_stats(st, c->control->clock_sync(), c->meta, c->last_seq, c->unmatched))
            csv_->push(row);
    };
    h.on_bye = [this, gen](uint32_t) { post(Event{Event::Kind::Bye, gen}); };
    h.on_closed = [this, gen] { post(Event{Event::Kind::ClientGone, gen}); };
    c->control = std::make_unique<ControlChannel>(std::move(h));
    c->control->start(std::move(control_fd_));
    hello_deadline_us_ = now_us() + kHelloTimeoutUs;
    MAYA_LOG(LogLevel::Info, kMod, "both channels connected; waiting for HELLO");
    fsm_.on(SEvent::ClientsConnected);
}

void Session::reject_hello(uint32_t bye_reason, const char *why) {
    MAYA_LOG(LogLevel::Warn, kMod, "HELLO rejected: %s", why);
    bye_reason_ = bye_reason;
    fsm_.on(SEvent::HelloRejected);
}

void Session::handle_handshake_event(const Event &e) {
    if (!conn_ || e.gen != conn_->gen)
        return;
    switch (e.kind) {
    case Event::Kind::Hello:
        // Size is checked against the real mode once the output is enabled (start_stream);
        // version and codec support are decidable now, before anything touches the hardware.
        switch (evaluate_hello(e.hello, 0, 0)) {
        case HelloVerdict::BadVersion:
            reject_hello(MAYA_BYE_REASON_VERSION, "protocol version mismatch");
            break;
        case HelloVerdict::NoHevc:
            reject_hello(MAYA_BYE_REASON_INTERNAL, "no HEVC decoder on the tablet");
            break;
        default:
            conn_->hello = e.hello;
            MAYA_LOG(LogLevel::Info, kMod, "HELLO ok: panel %ux%u, decoder '%s'", e.hello.panel_w,
                     e.hello.panel_h, e.hello.decoder_name);
            fsm_.on(SEvent::HelloOk);
            break;
        }
        break;
    case Event::Kind::ClientGone:
    case Event::Kind::Bye:
        MAYA_LOG(LogLevel::Info, kMod, "client left during the handshake");
        fsm_.on(SEvent::HelloRejected);
        break;
    case Event::Kind::ModeChanged:
    case Event::Kind::LoopDied:
        break;
    }
}

void Session::step_handshake() {
    pump(kSliceMs);
    // One event at a time: whatever follows a state change stays queued for the next state.
    process_events(
        fsm_, SState::Handshake, [this] { return pop_event(); },
        [this](const Event &e) { handle_handshake_event(e); });
    if (fsm_.state() == SState::Handshake && now_us() >= hello_deadline_us_) {
        MAYA_LOG(LogLevel::Warn, kMod, "no HELLO within 5 s; closing the connection");
        fsm_.on(SEvent::HandshakeTimeout);
    }
}

// ------------------------------------------------------------------------------------ Streaming

void Session::request_idr_from_other_thread() {
    std::lock_guard lk(loop_mu_);
    if (active_loop_)
        active_loop_->request_idr();
}

void Session::fail_stream(uint32_t bye_reason, const char *why) {
    MAYA_LOG(LogLevel::Error, kMod, "stream failed: %s", why);
    bye_reason_ = bye_reason;
    if (conn_)
        conn_->failed = true;
    fsm_.on(SEvent::ClientGone); // Streaming -> Teardown
}

void Session::on_encoded(const EncodedFrame &f, uint64_t t_capture_us, uint8_t qp, uint32_t bytes) {
    Conn &c = *conn_;
    const uint32_t seq = c.next_seq;
    // The client's STATS may refer to this seq as soon as the sender has written it: record first.
    c.meta.put(
        FrameMeta{seq, t_capture_us, bytes, qp, f.keyframe ? 'I' : (f.refinement ? 'R' : 'P')});
    if (submit_or_idr(c.stream->loop(), *c.sender, c.gate, c.idr_debt, now_us(), f, t_capture_us,
                      seq)) {
        ++c.next_seq; // continuous on the wire: a rejected frame does not consume a seq
        c.gate.on_success();
    }
}

Result<void> Session::build_stream(const Mode &m) {
    Conn &c = *conn_;
    StreamEnv env{*hw_->drm, *hw_->out, *hw_->va, *hw_->gov, hw_->req.c, hw_->ev.c, opts_.cfg};
    StreamHooks hooks;
    hooks.on_encoded = [this](const EncodedFrame &f, const FrameRecord &rec) {
        on_encoded(f, rec.t_capture_us, rec.qp, rec.bytes);
    };
    const uint64_t gen = c.gen, sid = ++c.stream_id;
    hooks.on_loop_exit = [this, gen, sid](const Error &) {
        Event e{Event::Kind::LoopDied, gen};
        e.stream_id = sid;
        post(e);
    };
    RandrEventWorker *worker = hw_->worker.get();
    hooks.on_randr = [worker](const xcb_generic_event_t &ev) { worker->post(ev); };
    auto sp = StreamPipeline::build(env, m, link_, std::move(hooks));
    if (!sp.ok())
        return sp.error();
    c.stream = std::move(sp).value();
    c.mode = m;

    MayaConfig cfg{};
    cfg.session_id = ++session_counter_;
    cfg.codec_fourcc = MAYA_FOURCC_HEVC;
    cfg.enc_w = static_cast<uint16_t>(c.stream->enc_w());
    cfg.enc_h = static_cast<uint16_t>(c.stream->enc_h());
    cfg.logical_w = static_cast<uint16_t>(m.width);
    cfg.logical_h = static_cast<uint16_t>(m.height);
    cfg.color_standard = 1; // BT.709
    cfg.color_range = 1;    // full
    cfg.scale_filter_hint = 0;
    cfg.link_class = link_ == LinkClass::Usb3 ? 1 : 0;
    if (!c.control->send_config(cfg)) {
        c.client_left = true;
        return Err(EPIPE, "control channel closed before CONFIG");
    }
    if (c.cursor)
        c.cursor->set_geometry(c.stream->rect(), Size{m.width, m.height});
    {
        std::lock_guard lk(loop_mu_);
        active_loop_ = &c.stream->loop();
    }
    if (auto st = c.stream->start(); !st.ok())
        return st;
    c.stream->loop().request_idr(); // first frame of a (re)built stream is an IDR
    c.restart.on_started(now_us());
    return Ok();
}

// Polls in <= 50 ms steps (stop-aware): RandR reports an active mode, the connector resolves to a
// CRTC, and kNeeded consecutive vblank waits on that CRTC look live (VblankSettle). The CRTC is
// re-resolved every step because it can move while Mutter configures the output.
bool Session::wait_vblank_live(uint64_t timeout_us) {
    Hw &hw = *hw_;
    const uint64_t t0 = now_us();
    VblankSettle settle;
    std::optional<VblankWaiter> waiter;
    uint32_t last_index = ~0u;
    unsigned steps = 0;
    bool noticed = false;
    while (now_us() - t0 < timeout_us) {
        if (stop_flag_ && stop_flag_->load(std::memory_order_relaxed))
            return false;
        if (!noticed && now_us() - t0 >= kVblankSettleNoticeUs) {
            noticed = true;
            MAYA_LOG(LogLevel::Info, kMod,
                     "waiting for virtual output vblank (up to %llu s after enable())",
                     static_cast<unsigned long long>(timeout_us / 1'000'000));
        }
        ++steps;
        auto mode = hw.out->current_mode();
        auto path = hw.drm->resolve_current(opts_.cfg.connector);
        if (!mode.ok() || !path.ok()) {
            settle.reset();
            ::usleep(20'000);
            continue;
        }
        if (!waiter) {
            auto w = VblankWaiter::open(hw.drm->card_node_path());
            if (!w.ok()) {
                MAYA_LOG(LogLevel::Warn, kMod, "vblank settle: %s", w.error().message.c_str());
                ::usleep(20'000);
                continue;
            }
            waiter.emplace(std::move(w).value());
        }
        if (path.value().crtc_index != last_index) {
            settle.reset();
            last_index = path.value().crtc_index;
        }
        auto s = waiter->wait(path.value().crtc_index, 50);
        if (!s.ok()) {
            settle.reset();
            ::usleep(20'000);
            continue;
        }
        if (!s.value()) {
            settle.reset();
            continue;
        }
        if (settle.feed(s.value()->seq, s.value()->elapsed_us)) {
            MAYA_LOG(LogLevel::Info, kMod,
                     "output vblank live: crtc_index=%u after %llu ms (%u steps, last seq=%u "
                     "elapsed_us=%llu)",
                     path.value().crtc_index,
                     static_cast<unsigned long long>((now_us() - t0) / 1000), steps, s.value()->seq,
                     static_cast<unsigned long long>(s.value()->elapsed_us));
            return true;
        }
    }
    return false;
}

bool Session::start_stream() {
    Conn &c = *conn_;
    Hw &hw = *hw_;
    c.attempted = true;
    hw.gov->on_state_change(PacerState::Active); // eager clock-boost acquire
    if (auto r = hw.out->enable(stop_flag_); !r.ok()) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, ("enable: " + r.error().message).c_str());
        return false;
    }
    hw.enabled = true;
    if (auto r = hw.out->set_tearfree(true); !r.ok())
        MAYA_LOG(LogLevel::Warn, kMod, "TearFree could not be enabled: %s",
                 r.error().message.c_str());
    // Mutter is still applying its monitor config for a while after enable(): wait until the
    // output has an active mode AND its KMS CRTC delivers real vblanks before building on it.
    if (!wait_vblank_live(kVblankSettleTimeoutUs)) {
        if (!(stop_flag_ && stop_flag_->load(std::memory_order_relaxed)))
            fail_stream(MAYA_BYE_REASON_INTERNAL,
                        "virtual output CRTC did not deliver vblanks within 10 s of enable()");
        return false;
    }
    auto m = hw.out->current_mode();
    if (!m.ok()) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, ("current_mode: " + m.error().message).c_str());
        return false;
    }
    if (evaluate_hello(c.hello, m.value().width, m.value().height) != HelloVerdict::Ok) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, "tablet decoder cannot handle the output mode");
        return false;
    }

    VideoSenderOptions so = session_sender_options();
    const uint64_t gen = c.gen;
    so.on_idle = [this] {
        std::lock_guard lk(loop_mu_);
        if (active_loop_)
            active_loop_->set_sender_busy(false);
    };
    so.on_disconnect = [this, gen] { post(Event{Event::Kind::ClientGone, gen}); };
    c.sender = std::make_unique<VideoSender>(std::move(so));
    if (!c.sender->ok()) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, "cannot create the video sender");
        return false;
    }
    // Attached BEFORE the loop starts: the first forced IDR must find a client.
    c.sender->attach(std::move(c.video_fd));

    CursorSink sink;
    ControlChannel *ctl = c.control.get();
    sink.on_shape = [ctl](const MayaCursorShape &s, std::span<const uint32_t> px) {
        ctl->send_cursor_shape(s, px);
    };
    sink.on_pos = [ctl](const MayaCursorPos &p) { ctl->send_cursor_pos(p); };
    if (auto cr = CursorTracker::create(std::move(sink)); cr.ok())
        c.cursor = std::move(cr).value();
    else
        MAYA_LOG(LogLevel::Warn, kMod, "cursor tracking disabled: %s", cr.error().message.c_str());

    if (auto r = build_stream(m.value()); !r.ok()) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, ("build: " + r.error().message).c_str());
        return false;
    }
    if (c.cursor) {
        if (auto r = c.cursor->start(); !r.ok())
            MAYA_LOG(LogLevel::Warn, kMod, "cursor start failed: %s", r.error().message.c_str());
        else
            c.cursor->resend();
    }
    c.started = true;
    c.started_us = now_us();
    MAYA_LOG(LogLevel::Info, kMod, "streaming %ux%u (%s)", m.value().width, m.value().height,
             link_ == LinkClass::Usb3 ? "usb3" : "usb2");
    return true;
}

// Stops and destroys the current stream, then lets the sender finish the frame it still holds:
// otherwise its late on_idle would hit the NEW loop, or the new loop's first IDR would be
// rejected as busy. A peer that does not drain it in time only costs an owed IDR.
void Session::drop_stream(const char *stats_tag) {
    Conn &c = *conn_;
    {
        std::lock_guard lk(loop_mu_);
        active_loop_ = nullptr;
    }
    if (!c.stream)
        return;
    c.stream->stop();
    if (stats_tag)
        log_stream_stats(stats_tag);
    c.stream.reset();
    if (c.sender && !c.sender->wait_idle(500))
        MAYA_LOG(LogLevel::Warn, kMod, "video frame still in flight 500 ms after the stream stop");
}

// Known limits (documented, accepted): start_stream() runs
// enable + VA + pipeline build on this thread (seconds), so stop latency is unbounded during it.
// Mode change while streaming: rebuild converter + pipeline, new CONFIG, forced IDR. The sender
// keeps its socket (and finishes any in-flight frame of the old mode first).
bool Session::rebuild_stream(const Mode &m) {
    Conn &c = *conn_;
    drop_stream("rebuild");
    c.restart_at_us.reset(); // a pending death-restart is superseded by this rebuild
    if (evaluate_hello(c.hello, m.width, m.height) != HelloVerdict::Ok) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, "tablet decoder cannot handle the new mode");
        return false;
    }
    if (auto r = build_stream(m); !r.ok()) {
        fail_stream(MAYA_BYE_REASON_INTERNAL, ("rebuild: " + r.error().message).c_str());
        return false;
    }
    if (c.cursor)
        c.cursor->resend(); // after CONFIG: the tablet may have reset its cursor state
    return true;
}

void Session::on_mode_changed(const Mode &m) {
    if (!conn_ || !conn_->started || m.width == 0 || m.height == 0)
        return;
    if (m.width == conn_->mode.width && m.height == conn_->mode.height)
        return;
    MAYA_LOG(LogLevel::Info, kMod, "mode change %ux%u -> %ux%u; rebuilding the stream",
             conn_->mode.width, conn_->mode.height, m.width, m.height);
    rebuild_stream(m);
}

// The capture loop died on its own (vblank timeout, DRM/X hangup): drop the stream and rebuild it
// a bounded number of times (RestartPolicy), each attempt scheduled through the event loop.
void Session::on_loop_died(const Event &e) {
    if (!conn_ || !conn_->stream || !is_current(e.gen, e.stream_id, conn_->gen, conn_->stream_id))
        return; // stale: an older connection or an already replaced stream
    MAYA_LOG(LogLevel::Error, kMod, "capture loop died; restarting the stream");
    drop_stream(nullptr);
    schedule_restart();
}

void Session::schedule_restart() {
    Conn &c = *conn_;
    if (auto at = c.restart.on_death(now_us()))
        c.restart_at_us = *at;
    else
        fail_stream(MAYA_BYE_REASON_INTERNAL, "capture loop keeps dying; giving up");
}

void Session::try_restart() {
    Conn &c = *conn_;
    if (c.stream || !c.restart_at_us || now_us() < *c.restart_at_us)
        return;
    c.restart_at_us.reset();
    auto m = hw_->out->current_mode(); // the mode may have changed while the loop was down
    const Mode mode = m.ok() ? m.value() : c.mode;
    if (auto r = build_stream(mode); !r.ok()) {
        MAYA_LOG(LogLevel::Warn, kMod, "stream restart failed: %s", r.error().message.c_str());
        drop_stream(nullptr); // started partially (start() failed): drop it
        schedule_restart();
        return;
    }
    MAYA_LOG(LogLevel::Info, kMod, "stream restarted");
    if (c.cursor)
        c.cursor->resend();
}

void Session::handle_streaming_event(const Event &e) {
    if (e.kind == Event::Kind::ModeChanged) {
        on_mode_changed(e.mode);
        return;
    }
    if (!conn_ || e.gen != conn_->gen)
        return;
    switch (e.kind) {
    case Event::Kind::ClientGone:
        MAYA_LOG(LogLevel::Info, kMod, "client disconnected");
        fsm_.on(SEvent::ClientGone);
        break;
    case Event::Kind::Bye:
        MAYA_LOG(LogLevel::Info, kMod, "client said BYE");
        fsm_.on(SEvent::ByeReceived);
        break;
    case Event::Kind::LoopDied:
        on_loop_died(e);
        break;
    default:
        break;
    }
}

void Session::step_streaming() {
    int slice_ms = kSliceMs;
    bool hold = false;
    if (conn_ && !conn_->started) {
        // Back off after failed streams: the client waits for CONFIG, the output stays off, and
        // events (disconnect, stop) are still handled below.
        const uint64_t wait_us = backoff_.remaining_us(now_us());
        hold = wait_us > 0;
        if (hold) {
            slice_ms = static_cast<int>(std::min<uint64_t>(kSliceMs, wait_us / 1000 + 1));
            if (!conn_->backoff_logged) {
                conn_->backoff_logged = true;
                MAYA_LOG(LogLevel::Warn, kMod,
                         "%u failed or short stream(s) in a row: enabling the output again in "
                         "%llu s",
                         backoff_.strikes(),
                         static_cast<unsigned long long>((wait_us + 999'999) / 1'000'000));
            }
        } else if (!start_stream()) {
            return;
        }
    }
    pump(slice_ms);
    process_events(
        fsm_, SState::Streaming, [this] { return pop_event(); },
        [this](const Event &e) { handle_streaming_event(e); });
    if (!hold && fsm_.state() == SState::Streaming && conn_) {
        try_restart();
        // An owed IDR with no further frame to carry the request (static desktop).
        if (conn_->stream && conn_->idr_debt.retry_due(now_us()))
            request_idr_from_other_thread();
    }
}

// ------------------------------------------------------------------------------------ Teardown

// Order (K-14 / carry-over 10): stop the capture loop BEFORE the output goes away, then BYE, then
// the output, then adb, then the listeners.
void Session::teardown_conn() {
    if (!conn_)
        return;
    Conn &c = *conn_;
    // Deviation from carry ruling 10 (cursor.stop last): the cursor sinks hold a raw
    // ControlChannel*, so the tracker must be stopped before the channel can go away, and it
    // must not emit anything after BYE.
    if (c.cursor)
        c.cursor->stop();
    {
        std::lock_guard lk(loop_mu_);
        active_loop_ = nullptr;
    }
    if (c.stream) {
        c.stream->stop();
        log_stream_stats("exit");
    }
    c.stream.reset();
    // Let the in-flight frame finish before BYE / detach so the peer sees a complete stream that
    // ends in BYE (K-14 in spirit). Only a peer that stopped reading may lose it; that is logged.
    if (c.sender && !c.sender->wait_idle(500))
        MAYA_LOG(LogLevel::Warn, kMod,
                 "in-flight video frame abandoned: peer did not drain it within 500 ms");
    if (c.control) {
        if (bye_reason_)
            c.control->send_bye(*bye_reason_);
        c.control->stop(); // does not fire on_closed; flushes a queued BYE best-effort
        const ClockSync &cs = c.control->clock_sync(); // control thread is gone: safe to read
        if (cs.valid())
            summary_.clock_offset_us = cs.offset_us();
    }
    if (c.sender) {
        c.sender->detach();
        const VideoSenderStats st = c.sender->stats();
        summary_.frames += st.frames;
        summary_.bytes += st.bytes;
        summary_.write_errors += st.write_errors;
        summary_.rejected_oversize += st.rejected_oversize;
        summary_.rejected_busy += st.rejected_busy;
        summary_.rejected_no_client += st.rejected_no_client;
        MAYA_LOG(
            LogLevel::Info, kMod, "connection sender: frames=%llu %s",
            static_cast<unsigned long long>(st.frames),
            format_rejects(st.rejected_oversize, st.rejected_busy, st.rejected_no_client).c_str());
        write_us_sum_ += static_cast<uint64_t>(st.write_us_avg) * st.frames;
        summary_.max_write_us = std::max(summary_.max_write_us, st.write_us_max);
        summary_.avg_write_us =
            summary_.frames ? static_cast<uint32_t>(write_us_sum_ / summary_.frames) : 0;
    }
    conn_.reset();
}

void Session::step_teardown() {
    // Captured before the connection goes away; applied after the output is off, so that the
    // delay runs from the disable. A stop request is not a failure.
    struct Ended {
        uint64_t streamed_us;
        bool failed;
    };
    std::optional<Ended> ended;
    if (conn_ && conn_->attempted && !fsm_.stopping())
        ended = Ended{conn_->started ? now_us() - conn_->started_us : 0,
                      conn_->failed && !conn_->client_left};
    teardown_conn();
    video_fd_.reset();
    control_fd_.reset();
    first_conn_us_ = 0;
    if (hw_ && hw_->enabled) {
        if (auto r = hw_->out->disable(); !r.ok())
            MAYA_LOG(LogLevel::Error, kMod, "disable failed: %s", r.error().message.c_str());
        hw_->enabled = false;
    }
    // Also after a failed enable(), which leaves `enabled` false but the clock boost held.
    if (hw_)
        hw_->gov->on_state_change(PacerState::Idle);
    if (ended)
        backoff_.on_stream_end(now_us(), ended->streamed_us, ended->failed);
    if (adb_ && reversed_) {
        (void)adb_->reverse_remove_all(device_.serial);
        reversed_ = false;
    }
    server_->release(Channel::Video);
    server_->release(Channel::Control);
    discard_events(); // everything pending belongs to the connection that just ended
    bye_reason_.reset();
    fsm_.on(SEvent::TeardownDone);
}

// fd count and RSS of this process (read on the Session thread; no extra thread). The hw tests
// gate fd/RSS stability on these lines, which works under setcap (no /proc/<pid>/fd access).
void Session::log_health(const char *tag) const {
    long fds = 0;
    if (DIR *d = ::opendir("/proc/self/fd")) {
        while (::readdir(d))
            ++fds;
        ::closedir(d);
        fds -= 3; // ".", ".." and the DIR's own fd
    }
    long long rss_kib = -1;
    if (FILE *f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (std::strncmp(line, "VmRSS:", 6) == 0) {
                rss_kib = std::atoll(line + 6);
                break;
            }
        std::fclose(f);
    }
    MAYA_LOG(LogLevel::Info, kMod, "%s fds=%ld rss_kib=%lld", tag, fds, rss_kib);
}

// Loop and pipeline counters of the current stream (Session thread; every field is an atomic or
// a snapshot, so this is safe while the capture thread runs).
void Session::log_stream_stats(const char *tag) {
    if (!conn_ || !conn_->stream) {
        MAYA_LOG(LogLevel::Info, kMod, "%s stream: none", tag);
        return;
    }
    StreamPipeline &sp = *conn_->stream;
    const LoopStats s = sp.loop().stats();
    const EncodePipeline &ep = sp.pipeline();
    using U = unsigned long long;
    MAYA_LOG(LogLevel::Info, kMod,
             "%s loop: wakeups=%llu idle_wakeups=%llu damage=%llu damage_filtered=%llu "
             "drm_wakeups=%llu vblanks=%llu fb_changes=%llu fb_unique=%llu captured=%llu "
             "capture_errors=%llu arms=%llu arm_skips=%llu retries=%llu timer_fires=%llu "
             "arm_failures=%llu stale_vblanks=%llu vblank_timeouts=%llu randr_events=%llu | "
             "pacer=%s busy=%d dirty=%d pending_idr=%d "
             "want_vblank=%d vblank_pending=%d | encoded=%llu encode_errors=%llu",
             tag, static_cast<U>(s.wakeups_total), static_cast<U>(s.wakeups_idle),
             static_cast<U>(s.damage_events), static_cast<U>(s.damage_filtered),
             static_cast<U>(s.drm_wakeups), static_cast<U>(s.vblanks), static_cast<U>(s.fb_changes),
             static_cast<U>(s.fb_unique), static_cast<U>(s.frames_captured),
             static_cast<U>(s.capture_errors), static_cast<U>(s.vblank_arms),
             static_cast<U>(s.vblank_arm_skips), static_cast<U>(s.vblank_retries),
             static_cast<U>(s.retry_timer_fires), static_cast<U>(s.vblank_arm_failures),
             static_cast<U>(s.vblank_stale), static_cast<U>(s.vblank_timeouts),
             static_cast<U>(s.randr_events), s.pacer_active ? "Active" : "Idle", s.sender_busy,
             s.pacer_dirty, s.pacer_pending_idr, s.want_vblank, s.vblank_pending,
             static_cast<U>(ep.frames_encoded()), static_cast<U>(ep.encode_errors()));
    if (conn_->sender) {
        const VideoSenderStats v = conn_->sender->stats();
        MAYA_LOG(
            LogLevel::Info, kMod, "%s sender: frames=%llu %s", tag, static_cast<U>(v.frames),
            format_rejects(v.rejected_oversize, v.rejected_busy, v.rejected_no_client).c_str());
    }
}

void Session::finish() {
    conn_.reset();
    hw_.reset();
    log_health("exit");
    if (csv_) {
        csv_->close();
        if (csv_->dropped())
            MAYA_LOG(LogLevel::Warn, kMod, "stats CSV dropped %llu rows",
                     static_cast<unsigned long long>(csv_->dropped()));
    }
    MAYA_LOG(LogLevel::Info, kMod,
             "summary: frames=%llu bytes=%llu avg_write_us=%u max_write_us=%u %s "
             "write_errors=%llu clock_offset_us=%lld csv=%s",
             static_cast<unsigned long long>(summary_.frames),
             static_cast<unsigned long long>(summary_.bytes), summary_.avg_write_us,
             summary_.max_write_us,
             format_rejects(summary_.rejected_oversize, summary_.rejected_busy,
                            summary_.rejected_no_client)
                 .c_str(),
             static_cast<unsigned long long>(summary_.write_errors),
             static_cast<long long>(summary_.clock_offset_us),
             summary_.csv_path.empty() ? "-" : summary_.csv_path.c_str());
}

} // namespace maya
