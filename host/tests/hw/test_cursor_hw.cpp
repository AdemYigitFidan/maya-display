// Hardware test (label "hw"): CursorTracker against the real X server with the virtual
// output enabled. xdotool moves the real pointer, so run it only with the user present.
#include <gtest/gtest.h>
#include <xcb/xcb.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cursor_tracker.hpp"
#include "hw_common.hpp"
#include "randr.hpp"

namespace maya {
namespace {

using namespace std::chrono_literals;

struct Collector {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<MayaCursorPos> pos;
    std::vector<MayaCursorShape> shapes;
    std::vector<std::vector<uint32_t>> shape_px;

    CursorSink sink() {
        CursorSink s;
        s.on_shape = [this](const MayaCursorShape &h, std::span<const uint32_t> px) {
            std::lock_guard<std::mutex> lk(mu);
            shapes.push_back(h);
            shape_px.emplace_back(px.begin(), px.end());
            cv.notify_all();
        };
        s.on_pos = [this](const MayaCursorPos &p) {
            std::lock_guard<std::mutex> lk(mu);
            pos.push_back(p);
            cv.notify_all();
        };
        return s;
    }
    template <class Pred> bool wait(std::chrono::milliseconds d, Pred pred) {
        std::unique_lock<std::mutex> lk(mu);
        return cv.wait_for(lk, d, pred);
    }
};

// Saves the real pointer position on construction and moves it back on destruction
// (also when an ASSERT returns early).
class PointerRestore {
  public:
    PointerRestore() {
        FILE *f = ::popen("xdotool getmouselocation --shell", "r");
        if (!f)
            return;
        char line[128];
        while (std::fgets(line, sizeof line, f)) {
            int v;
            if (std::sscanf(line, "X=%d", &v) == 1)
                x_ = v;
            else if (std::sscanf(line, "Y=%d", &v) == 1)
                y_ = v;
        }
        ::pclose(f);
        valid_ = x_ >= 0 && y_ >= 0;
    }
    PointerRestore(const PointerRestore &) = delete;
    PointerRestore &operator=(const PointerRestore &) = delete;
    ~PointerRestore() {
        if (!valid_)
            return;
        const std::string cmd =
            "xdotool mousemove " + std::to_string(x_) + " " + std::to_string(y_);
        (void)!std::system(cmd.c_str());
    }

  private:
    int x_ = -1, y_ = -1;
    bool valid_ = false;
};

void xdotool_move(int x, int y) {
    const std::string cmd = "xdotool mousemove " + std::to_string(x) + " " + std::to_string(y);
    ASSERT_EQ(std::system(cmd.c_str()), 0) << cmd;
}

// A second X client holding an active pointer grab, as GNOME Shell does in the overview.
// The grab uses a fixed cursor, so pointer motion cannot raise XFixes cursor notifications
// (those would make the tracker report a position even without raw motion events).
class ForeignPointerGrab {
  public:
    ForeignPointerGrab() : conn_(xcb_connect(nullptr, nullptr)) {
        if (xcb_connection_has_error(conn_))
            return;
        const xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(conn_)).data->root;
        const xcb_font_t font = xcb_generate_id(conn_);
        xcb_open_font(conn_, font, 6, "cursor");
        const xcb_cursor_t cursor = xcb_generate_id(conn_);
        constexpr uint16_t kCrosshair = 34; // XC_crosshair
        xcb_create_glyph_cursor(conn_, cursor, font, font, kCrosshair, kCrosshair + 1, 0, 0, 0,
                                0xFFFF, 0xFFFF, 0xFFFF);
        xcb_grab_pointer_reply_t *r = xcb_grab_pointer_reply(
            conn_,
            xcb_grab_pointer(conn_, 0, root, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_ASYNC,
                             XCB_GRAB_MODE_ASYNC, XCB_WINDOW_NONE, cursor, XCB_CURRENT_TIME),
            nullptr);
        held_ = r && r->status == XCB_GRAB_STATUS_SUCCESS;
        std::free(r);
    }
    ForeignPointerGrab(const ForeignPointerGrab &) = delete;
    ForeignPointerGrab &operator=(const ForeignPointerGrab &) = delete;
    // Disconnecting also releases the font and cursor.
    ~ForeignPointerGrab() {
        if (held_) {
            xcb_ungrab_pointer(conn_, XCB_CURRENT_TIME);
            xcb_flush(conn_);
        }
        xcb_disconnect(conn_);
    }
    bool held() const { return held_; }

  private:
    xcb_connection_t *conn_;
    bool held_ = false;
};

class HwCursor : public ::testing::Test {
  protected:
    void SetUp() override {
        auto r = hw::open_all();
        ASSERT_TRUE(r.ok()) << r.error().message;
        env = std::move(r).value();
        ASSERT_TRUE(env->out->enable().ok());
        std::this_thread::sleep_for(1500ms);
        auto m = env->out->current_mode();
        ASSERT_TRUE(m.ok()) << m.error().message;
        mode = m.value();
        auto randr = make_xcb_randr(env->req.c);
        auto outs = randr->list_outputs_current();
        ASSERT_TRUE(outs.ok()) << outs.error().message;
        bool found = false;
        for (const auto &o : outs.value())
            if (o.name == env->out->randr_name() && o.connected && o.crtc_active) {
                rc =
                    Rect{static_cast<uint32_t>(std::max<int32_t>(o.x, 0)),
                         static_cast<uint32_t>(std::max<int32_t>(o.y, 0)), mode.width, mode.height};
                found = true;
            }
        ASSERT_TRUE(found) << "virtual output not active in RandR";
    }
    std::unique_ptr<hw::Env> env;
    Mode mode{};
    Rect rc{};
};

TEST_F(HwCursor, ShapeAndPosFollowXdotool) {
    PointerRestore restore;
    Collector col;
    auto t = CursorTracker::create(col.sink());
    ASSERT_TRUE(t.ok()) << t.error().message;
    auto tracker = std::move(t).value();
    const Size sz{rc.w, rc.h};
    tracker->set_geometry(rc, sz);
    ASSERT_TRUE(tracker->start().ok());

    ASSERT_TRUE(col.wait(2s, [&] { return !col.shapes.empty(); })) << "no initial shape";
    {
        std::lock_guard<std::mutex> lk(col.mu);
        const auto &h = col.shapes.front();
        const auto &px = col.shape_px.front();
        ASSERT_EQ(px.size(), static_cast<size_t>(h.w) * h.h);
        for (uint32_t p : px) {
            if ((p >> 24) == 0) {
                EXPECT_EQ(p, 0u);
            }
        }
    }

    xdotool_move(static_cast<int>(rc.x) + 100, static_cast<int>(rc.y) + 100);
    EXPECT_TRUE(col.wait(200ms, [&] {
        for (const auto &p : col.pos)
            if (p.visible == 1 && p.x == 100 && p.y == 100)
                return true;
        return false;
    })) << "no on_pos{visible=1,100,100} within 200 ms";

    xdotool_move(10, 10);
    EXPECT_TRUE(col.wait(200ms, [&] { return !col.pos.empty() && col.pos.back().visible == 0; }))
        << "no on_pos{visible=0} after leaving the output";
    tracker->stop();
}

TEST_F(HwCursor, PosFollowsWhileAnotherClientGrabsPointer) {
    PointerRestore restore;
    Collector col;
    auto t = CursorTracker::create(col.sink());
    ASSERT_TRUE(t.ok()) << t.error().message;
    auto tracker = std::move(t).value();
    tracker->set_geometry(rc, Size{rc.w, rc.h});
    ASSERT_TRUE(tracker->start().ok());

    const auto seen = [&col](int x, int y) {
        for (const auto &p : col.pos)
            if (p.visible == 1 && p.x == x && p.y == y)
                return true;
        return false;
    };
    xdotool_move(static_cast<int>(rc.x) + 100, static_cast<int>(rc.y) + 100);
    ASSERT_TRUE(col.wait(1s, [&] { return seen(100, 100); }));

    // Declared after restore, so the grab is released before the pointer is moved back.
    ForeignPointerGrab grab; // held well under 2 s
    ASSERT_TRUE(grab.held()) << "could not grab the pointer (is a menu or the overview open?)";
    std::this_thread::sleep_for(200ms); // let the grab's cursor change pass through
    {
        std::lock_guard<std::mutex> lk(col.mu);
        col.pos.clear();
    }
    xdotool_move(static_cast<int>(rc.x) + 300, static_cast<int>(rc.y) + 200);
    EXPECT_TRUE(col.wait(500ms, [&] { return seen(300, 200); }))
        << "no on_pos while another client holds a pointer grab";
}

TEST_F(HwCursor, IdleNoWakeups) {
    Collector col;
    auto t = CursorTracker::create(col.sink());
    ASSERT_TRUE(t.ok()) << t.error().message;
    auto tracker = std::move(t).value();
    const Size sz{rc.w, rc.h};
    tracker->set_geometry(rc, sz);
    ASSERT_TRUE(tracker->start().ok());
    ASSERT_TRUE(col.wait(2s, [&] { return !col.pos.empty(); }));
    std::this_thread::sleep_for(500ms); // let the initial burst settle
    size_t before;
    {
        std::lock_guard<std::mutex> lk(col.mu);
        before = col.pos.size();
    }
    std::this_thread::sleep_for(3s);
    {
        std::lock_guard<std::mutex> lk(col.mu);
        EXPECT_EQ(col.pos.size(), before) << "on_pos fired while the pointer was idle";
    }
    tracker->stop();
}

} // namespace
} // namespace maya
