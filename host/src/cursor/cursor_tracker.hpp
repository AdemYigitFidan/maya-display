#pragma once
#include <xcb/xcb.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "cursor_math.hpp"
#include "log_throttle.hpp"
#include "maya_proto.h"
#include "result.hpp"
#include "unique_fd.hpp"

namespace maya {

// Callbacks run on the tracker thread and must not block.
struct CursorSink {
    // Pixels are straight (un-premultiplied) ARGB, w*h elements; valid only during the call.
    std::function<void(const MayaCursorShape &, std::span<const uint32_t>)> on_shape;
    std::function<void(const MayaCursorPos &)> on_pos;
};

// Limits: a cursor image whose CURSOR_SHAPE message (12-byte header + w*h*4) would exceed
// MAYA_MAX_PAYLOAD is skipped with a warning (the previous shape stays in effect).
// Single-use: start() after stop() returns EALREADY; create a new tracker instead.
// Watches the pointer on its own xcb connection: XFixes cursor-change events for the shape,
// XInput2 raw motion (coalesced to <= 120 Hz) for the position. Idle = zero wakeups.
class CursorTracker {
  public:
    static Result<std::unique_ptr<CursorTracker>> create(CursorSink sink);
    ~CursorTracker();
    CursorTracker(const CursorTracker &) = delete;
    CursorTracker &operator=(const CursorTracker &) = delete;

    Result<void> start();
    void stop();

    // Thread-safe. Called on mode changes; the position is re-evaluated immediately.
    void set_geometry(Rect output_rect, Size logical);
    // Thread-safe. New client: current shape and position are emitted again.
    void resend();

  private:
    CursorTracker(CursorSink sink, xcb_connection_t *conn);
    Result<void> init();
    void run();
    void wake();
    bool drain_events();
    void fetch_cursor(bool force_shape);
    void query_pointer();
    void emit_pos(int root_x, int root_y, bool force);
    void arm_timer(uint64_t at_us);

    struct Geometry {
        Rect rect{0, 0, 0, 0};
        Size logical{0, 0};
    };

    CursorSink sink_;
    xcb_connection_t *conn_;
    xcb_window_t root_ = 0;
    uint8_t xfixes_first_event_ = 0;
    uint8_t xi_opcode_ = 0;
    UniqueFd wake_fd_, timer_fd_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> resend_{false};
    std::atomic<bool> geom_dirty_{false};
    bool started_ = false;
    LogThrottle fetch_throttle_;
    uint32_t oversized_w_ = 0, oversized_h_ = 0;

    std::mutex mu_;
    Geometry geom_; // guarded by mu_

    // Tracker-thread state.
    Geometry geo_;
    MotionCoalescer coalescer_;
    std::vector<uint32_t> pixels_;
    MayaCursorShape shape_{};
    bool have_shape_ = false;
    int last_root_x_ = 0, last_root_y_ = 0;
    bool have_root_pos_ = false;
    MayaCursorPos last_pos_{};
    bool have_pos_ = false;
};

} // namespace maya
