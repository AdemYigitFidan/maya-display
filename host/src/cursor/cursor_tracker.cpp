#include "cursor_tracker.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <xcb/xfixes.h>
#include <xcb/xinput.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "clock.hpp"
#include "log.hpp"

namespace maya {
namespace {

struct FreeDeleter {
    void operator()(void *p) const noexcept { std::free(p); }
};
template <class T> using XcbPtr = std::unique_ptr<T, FreeDeleter>;

struct ConnDeleter {
    void operator()(xcb_connection_t *c) const noexcept {
        if (c)
            xcb_disconnect(c);
    }
};

constexpr const char *kMod = "cursor";

} // namespace

CursorTracker::CursorTracker(CursorSink sink, xcb_connection_t *conn)
    : sink_(std::move(sink)), conn_(conn) {}

CursorTracker::~CursorTracker() {
    stop();
    if (conn_)
        xcb_disconnect(conn_);
}

Result<std::unique_ptr<CursorTracker>> CursorTracker::create(CursorSink sink) {
    if (!sink.on_shape || !sink.on_pos)
        return Err(EINVAL, "CursorTracker: on_shape and on_pos are required");
    int scr = 0;
    std::unique_ptr<xcb_connection_t, ConnDeleter> conn(xcb_connect(nullptr, &scr));
    if (!conn || xcb_connection_has_error(conn.get()))
        return Err(ECONNREFUSED, "CursorTracker: cannot open X connection (is DISPLAY set?)");
    std::unique_ptr<CursorTracker> t(new CursorTracker(std::move(sink), conn.get()));
    (void)conn.release(); // owned by t from here (disconnected in its destructor)
    if (auto r = t->init(); !r)
        return r.error();
    return t;
}

Result<void> CursorTracker::init() {
    root_ = xcb_setup_roots_iterator(xcb_get_setup(conn_)).data->root;

    const xcb_query_extension_reply_t *fx = xcb_get_extension_data(conn_, &xcb_xfixes_id);
    if (!fx || !fx->present)
        return Err(ENOTSUP, "CursorTracker: XFixes extension missing");
    xfixes_first_event_ = fx->first_event;
    XcbPtr<xcb_xfixes_query_version_reply_t> fv(
        xcb_xfixes_query_version_reply(conn_, xcb_xfixes_query_version(conn_, 4, 0), nullptr));
    if (!fv)
        return Err(ENOTSUP, "CursorTracker: xcb_xfixes_query_version failed");

    const xcb_query_extension_reply_t *xi = xcb_get_extension_data(conn_, &xcb_input_id);
    if (!xi || !xi->present)
        return Err(ENOTSUP, "CursorTracker: XInput extension missing");
    xi_opcode_ = xi->major_opcode;
    // The XI2 handshake is mandatory before any XI2 event selection, and the announced version
    // changes server behaviour: a 2.0 client gets no raw events while another client holds a
    // grab (e.g. GNOME Shell's Activities overview); from 2.1 on, root selections always do.
    XcbPtr<xcb_input_xi_query_version_reply_t> iv(
        xcb_input_xi_query_version_reply(conn_, xcb_input_xi_query_version(conn_, 2, 2), nullptr));
    if (!iv || iv->major_version < 2)
        return Err(ENOTSUP, "CursorTracker: XInput 2.0 not available");
    if (iv->major_version == 2 && iv->minor_version < 1)
        MAYA_LOG(LogLevel::Warn, kMod,
                 "server offers only XInput 2.%u; the cursor freezes while a client holds a grab",
                 static_cast<unsigned>(iv->minor_version));
    else
        MAYA_LOG(LogLevel::Debug, kMod, "XInput %u.%u", static_cast<unsigned>(iv->major_version),
                 static_cast<unsigned>(iv->minor_version));

    xcb_void_cookie_t c1 = xcb_xfixes_select_cursor_input_checked(
        conn_, root_, XCB_XFIXES_CURSOR_NOTIFY_MASK_DISPLAY_CURSOR);
    struct {
        xcb_input_event_mask_t head;
        uint32_t mask;
    } em{};
    em.head.deviceid = XCB_INPUT_DEVICE_ALL_MASTER;
    em.head.mask_len = 1; // 4-byte words
    em.mask = XCB_INPUT_XI_EVENT_MASK_RAW_MOTION;
    xcb_void_cookie_t c2 = xcb_input_xi_select_events_checked(conn_, root_, 1, &em.head);
    XcbPtr<xcb_generic_error_t> e1(xcb_request_check(conn_, c1));
    XcbPtr<xcb_generic_error_t> e2(xcb_request_check(conn_, c2));
    if (e1)
        return Err(EIO, "CursorTracker: xfixes_select_cursor_input failed");
    if (e2)
        return Err(EIO, "CursorTracker: xi_select_events(RawMotion) failed");

    wake_fd_.reset(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    timer_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK));
    if (!wake_fd_ || !timer_fd_) {
        const int e = errno;
        return Err(e, std::string("CursorTracker: eventfd/timerfd failed: ") + std::strerror(e));
    }
    return Ok();
}

Result<void> CursorTracker::start() {
    if (started_)
        return Err(EALREADY, "CursorTracker already started");
    started_ = true;
    stop_ = false;
    resend_ = true; // initial shape + position
    thread_ = std::thread([this] { run(); });
    return Ok();
}

void CursorTracker::stop() {
    if (!thread_.joinable())
        return;
    stop_ = true;
    wake();
    thread_.join();
}

void CursorTracker::wake() {
    const uint64_t one = 1;
    ssize_t n;
    do {
        n = ::write(wake_fd_.get(), &one, sizeof(one));
    } while (n < 0 && errno == EINTR);
}

void CursorTracker::set_geometry(Rect output_rect, Size logical) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        geom_ = Geometry{output_rect, logical};
    }
    geom_dirty_ = true;
    wake();
}

void CursorTracker::resend() {
    resend_ = true;
    wake();
}

void CursorTracker::arm_timer(uint64_t at_us) {
    itimerspec its{};
    its.it_value.tv_sec = static_cast<time_t>(at_us / 1000000u);
    its.it_value.tv_nsec = static_cast<long>((at_us % 1000000u) * 1000u);
    if (its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0)
        its.it_value.tv_nsec = 1; // zero would disarm
    (void)::timerfd_settime(timer_fd_.get(), TFD_TIMER_ABSTIME, &its, nullptr);
}

void CursorTracker::emit_pos(int root_x, int root_y, bool force) {
    last_root_x_ = root_x;
    last_root_y_ = root_y;
    have_root_pos_ = true;
    MayaCursorPos p{};
    p.shape_id = have_shape_ ? shape_.shape_id : 0;
    if (auto m = map_cursor(root_x, root_y, geo_.rect, geo_.logical)) {
        p.x = m->x;
        p.y = m->y;
        p.visible = 1;
    }
    if (!force && have_pos_ && last_pos_.x == p.x && last_pos_.y == p.y &&
        last_pos_.visible == p.visible && last_pos_.shape_id == p.shape_id)
        return;
    if (!have_pos_ || last_pos_.visible != p.visible)
        MAYA_LOG(LogLevel::Debug, kMod, "cursor %s (root %d,%d; output %ux%u+%u+%u)",
                 p.visible ? "visible" : "hidden", root_x, root_y, geo_.logical.w, geo_.logical.h,
                 geo_.rect.x, geo_.rect.y);
    last_pos_ = p;
    have_pos_ = true;
    sink_.on_pos(p);
}

// Fetches the current cursor image (and pointer position). force_shape re-emits an unchanged shape.
void CursorTracker::fetch_cursor(bool force_shape) {
    XcbPtr<xcb_xfixes_get_cursor_image_reply_t> r(
        xcb_xfixes_get_cursor_image_reply(conn_, xcb_xfixes_get_cursor_image(conn_), nullptr));
    if (!r) {
        if (fetch_throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log)
            MAYA_LOG(LogLevel::Warn, kMod, "xfixes_get_cursor_image failed");
        return;
    }
    fetch_throttle_.on_success();
    const uint64_t bytes = uint64_t{r->width} * r->height * 4u + sizeof(MayaCursorShape);
    if (bytes > MAYA_MAX_PAYLOAD) {
        if (r->width != oversized_w_ || r->height != oversized_h_) {
            oversized_w_ = r->width;
            oversized_h_ = r->height;
            MAYA_LOG(LogLevel::Warn, kMod, "cursor image %ux%u too large (%llu B > %u B); skipped",
                     r->width, r->height, static_cast<unsigned long long>(bytes),
                     static_cast<unsigned>(MAYA_MAX_PAYLOAD));
        }
        return;
    }
    const uint32_t *src = xcb_xfixes_get_cursor_image_cursor_image(r.get());
    const size_t n = static_cast<size_t>(r->width) * r->height;
    if (static_cast<size_t>(xcb_xfixes_get_cursor_image_cursor_image_length(r.get())) < n) {
        if (fetch_throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log)
            MAYA_LOG(LogLevel::Warn, kMod, "short cursor image reply (%ux%u)", r->width, r->height);
        return;
    }
    pixels_.resize(n);
    // Each element is 0xAARRGGBB premultiplied == protocol memory order B,G,R,A after
    // un-premultiply.
    for (size_t i = 0; i < n; ++i)
        pixels_[i] = unpremultiply_argb(src[i]);
    const int16_t hx = static_cast<int16_t>(std::min<unsigned>(r->xhot, 32767));
    const int16_t hy = static_cast<int16_t>(std::min<unsigned>(r->yhot, 32767));
    const uint32_t id = shape_hash(r->width, r->height, hx, hy, pixels_);
    if (force_shape || !have_shape_ || id != shape_.shape_id) {
        shape_ = MayaCursorShape{id, r->width, r->height, hx, hy};
        have_shape_ = true;
        if (log_level() <= LogLevel::Debug) {
            const bool transparent = std::all_of(pixels_.begin(), pixels_.end(),
                                                 [](uint32_t p) { return (p >> 24) == 0; });
            MAYA_LOG(LogLevel::Debug, kMod, "cursor shape %08x: %ux%u hot %d,%d%s", id, r->width,
                     r->height, hx, hy, transparent ? ", all pixels transparent" : "");
        }
        sink_.on_shape(shape_, pixels_);
    }
    emit_pos(r->x, r->y, force_shape);
}

void CursorTracker::query_pointer() {
    XcbPtr<xcb_query_pointer_reply_t> r(
        xcb_query_pointer_reply(conn_, xcb_query_pointer(conn_, root_), nullptr));
    if (r)
        emit_pos(r->root_x, r->root_y, false);
}

// Returns false when the connection died.
bool CursorTracker::drain_events() {
    // Replies waited for inside the handlers can queue more events, hence the loop-until-empty.
    while (XcbPtr<xcb_generic_event_t> ev{xcb_poll_for_event(conn_)}) {
        const uint8_t type = ev->response_type & 0x7Fu;
        if (type == xfixes_first_event_ + XCB_XFIXES_CURSOR_NOTIFY) {
            fetch_cursor(false);
        } else if (type == XCB_GE_GENERIC) {
            auto *ge = reinterpret_cast<xcb_ge_generic_event_t *>(ev.get());
            if (ge->extension == xi_opcode_ && ge->event_type == XCB_INPUT_RAW_MOTION) {
                const auto d = coalescer_.on_motion(now_us());
                if (d.act == MotionCoalescer::Decision::Act::QueryNow)
                    query_pointer();
                else if (d.act == MotionCoalescer::Decision::Act::ArmUntil)
                    arm_timer(d.at_us);
            }
        }
    }
    return !xcb_connection_has_error(conn_);
}

void CursorTracker::run() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        geo_ = geom_;
    }
    pollfd fds[3] = {{xcb_get_file_descriptor(conn_), POLLIN, 0},
                     {timer_fd_.get(), POLLIN, 0},
                     {wake_fd_.get(), POLLIN, 0}};
    for (;;) {
        // Flush before sleeping; drain first so events queued by earlier replies are handled.
        if (!drain_events()) {
            MAYA_LOG(LogLevel::Error, kMod, "X connection lost; cursor tracking stopped");
            return;
        }
        xcb_flush(conn_);
        if (stop_)
            return;
        const bool geo_changed = geom_dirty_.exchange(false);
        if (geo_changed) {
            std::lock_guard<std::mutex> lk(mu_);
            geo_ = geom_;
        }
        if (resend_.exchange(false)) {
            fetch_cursor(true);
            continue; // replies may have queued events
        }
        if (geo_changed) {
            if (have_root_pos_)
                emit_pos(last_root_x_, last_root_y_, false);
            else
                query_pointer();
            continue;
        }
        if (int rc = ::poll(fds, 3, -1); rc < 0) {
            if (errno == EINTR)
                continue;
            MAYA_LOG(LogLevel::Error, kMod, "poll failed: %s", std::strerror(errno));
            return;
        }
        if (fds[1].revents & POLLIN) {
            uint64_t exp;
            if (::read(timer_fd_.get(), &exp, sizeof(exp)) > 0 &&
                coalescer_.on_timer(now_us()).act == MotionCoalescer::Decision::Act::QueryNow)
                query_pointer();
        }
        if (fds[2].revents & POLLIN) {
            uint64_t exp;
            (void)!::read(wake_fd_.get(), &exp, sizeof(exp));
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            MAYA_LOG(LogLevel::Error, kMod, "X connection closed; cursor tracking stopped");
            return;
        }
    }
}

} // namespace maya
