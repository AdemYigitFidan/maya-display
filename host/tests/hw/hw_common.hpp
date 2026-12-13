#pragma once
// Shared helpers for the hardware tests (label "hw"). They need the real AMD
// GPU, an X11 session, CAP_SYS_ADMIN on the binary and a writable sysfs
// connector "status" file (see host/scripts/dev-setcap.sh and the udev draft).
#include <unistd.h>

#include <xcb/xcb.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "config.hpp"
#include "drm_device.hpp"
#include "randr.hpp"
#include "result.hpp"
#include "virtual_output.hpp"

namespace maya::hw {

inline std::string connector_name() {
    const char *e = std::getenv("MAYA_TEST_CONNECTOR");
    return (e && *e) ? e : "DP-5";
}

// Number of entries in /proc/self/fd (the directory iterator's own fd is
// counted identically on every call, so differences are meaningful).
inline int count_fds() {
    int n = 0;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator("/proc/self/fd", ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        ++n;
    return n;
}

// Starts gen_activity.sh <verb> (scroll, levels, ...); always stops it on destruction.
// Needs MAYA_GEN_ACTIVITY_PATH (set by tests/hw/CMakeLists.txt for every hw target).
class Activity {
  public:
    // Kills any xterm left by an earlier (killed) run; harmless when none exists.
    static void stop_stale() {
        const std::string cmd =
            std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' stop >/dev/null 2>&1";
        (void)!std::system(cmd.c_str());
    }
    Activity() = default;
    Activity(const Activity &) = delete;
    Activity &operator=(const Activity &) = delete;
    bool start(const char *verb = "scroll") {
        const std::string cmd = std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' " + verb;
        started_ = std::system(cmd.c_str()) == 0;
        return started_;
    }
    void stop() {
        if (!started_)
            return;
        const std::string cmd = std::string("'") + MAYA_GEN_ACTIVITY_PATH + "' stop";
        if (std::system(cmd.c_str()) != 0)
            std::fprintf(stderr, "warning: gen_activity.sh stop failed\n");
        started_ = false;
    }
    ~Activity() { stop(); }

  private:
    bool started_ = false;
};

struct XcbConn {
    xcb_connection_t *c = nullptr;
    XcbConn() = default;
    explicit XcbConn(xcb_connection_t *p) : c(p) {}
    XcbConn(XcbConn &&o) noexcept : c(std::exchange(o.c, nullptr)) {}
    XcbConn &operator=(XcbConn &&o) noexcept {
        if (this != &o) {
            reset();
            c = std::exchange(o.c, nullptr);
        }
        return *this;
    }
    XcbConn(const XcbConn &) = delete;
    XcbConn &operator=(const XcbConn &) = delete;
    ~XcbConn() { reset(); }
    void reset() {
        if (c)
            xcb_disconnect(c);
        c = nullptr;
    }
};

// RAII: whatever happens, the virtual output is switched OFF on destruction.
class OutputGuard {
  public:
    explicit OutputGuard(VirtualOutput &o) : out_(&o) {}
    OutputGuard(const OutputGuard &) = delete;
    OutputGuard &operator=(const OutputGuard &) = delete;
    ~OutputGuard() {
        if (!out_)
            return;
        if (auto r = out_->disable(); !r.ok())
            std::fprintf(stderr,
                         "WARNING: failed to switch the virtual output OFF: %s\n"
                         "Recover: xrandr --output <DisplayPort-N> --off; then "
                         "echo off > <sysfs card>-<connector>/status\n",
                         r.error().message.c_str());
    }

  private:
    VirtualOutput *out_;
};

// Everything a hw test needs. Member order matters: the guard is destroyed
// first (output off), the connections last.
struct Env {
    XcbConn req, ev;
    std::unique_ptr<DrmDevice> drm;
    KmsPath path{};
    std::unique_ptr<VirtualOutput> out;
    std::unique_ptr<OutputGuard> guard;
    std::string status_path;

    // Polls RandR until our output is connected with an active CRTC and a mode (or timeout).
    // Start gen_activity.sh only AFTER this: while only eDP exists, the xterm placed at +2000+100
    // lands on eDP and never appears on the virtual output (idle stream, no frames).
    bool wait_output_enabled(int timeout_ms) {
        auto randr = make_xcb_randr(req.c);
        const std::string name = out->randr_name();
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            if (auto outs = randr->list_outputs_current(); outs.ok())
                for (const auto &o : outs.value())
                    if (o.name == name && o.connected && o.crtc_active && o.current_mode)
                        return true;
            if (std::chrono::steady_clock::now() >= end)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    // KMS path (needs an ACTIVE crtc): call only after enable().
    Result<void> resolve_path() {
        auto p = drm->resolve_current(connector_name());
        if (!p.ok())
            return p.error();
        path = p.value();
        return Ok();
    }
};

inline Result<std::unique_ptr<Env>> open_all() {
    auto env = std::make_unique<Env>();
    int scr = 0;
    env->req = XcbConn(xcb_connect(nullptr, &scr));
    if (!env->req.c || xcb_connection_has_error(env->req.c))
        return Err(ECONNREFUSED, "cannot open X connection (is DISPLAY set?)");
    env->ev = XcbConn(xcb_connect(nullptr, &scr));
    if (!env->ev.c || xcb_connection_has_error(env->ev.c))
        return Err(ECONNREFUSED, "cannot open second X connection");

    const std::string conn = connector_name();
    {
        // The tablet EDID is loaded through this runtime (non-persistent) parameter; without
        // it the emulated sink only offers the 640x480 fallback mode.
        std::ifstream f("/sys/module/drm/parameters/edid_firmware");
        std::string v;
        std::getline(f, v);
        if (v.find(conn) == std::string::npos)
            return Err(ENOENT,
                       "drm.edid_firmware (currently '" + v + "') does not mention " + conn +
                           ": the virtual output would only offer 640x480. It is reset at every "
                           "boot. Fix (needs root, user approval): echo "
                           "'" +
                           conn +
                           ":edid/maya-ideatabpro.bin' | sudo tee "
                           "/sys/module/drm/parameters/edid_firmware   (undo: echo '' | sudo tee "
                           "the same file)");
    }
    auto d = DrmDevice::open_amd_with_connector(conn);
    if (!d.ok())
        return d.error();
    env->drm = std::make_unique<DrmDevice>(std::move(d).value());

    env->status_path = env->drm->sysfs_card_path() + "-" + conn + "/status";
    if (::access(env->status_path.c_str(), W_OK) != 0)
        return Err(
            EACCES,
            env->status_path +
                " is not writable by this user. hw tests FAIL (never skip) without it. Fix: "
                "install host/packaging/udev/70-maya-mirror.rules (see its header), make sure "
                "you are in the 'video' group (run via `sg video -c '...'` or re-login), and "
                "apply host/scripts/dev-setcap.sh to the build directory.");

    Config cfg;
    cfg.connector = conn;
    auto vo = VirtualOutput::create(cfg, *env->drm, env->req.c);
    if (!vo.ok())
        return vo.error();
    env->out = std::make_unique<VirtualOutput>(std::move(vo).value());
    env->guard = std::make_unique<OutputGuard>(*env->out);
    // Known starting state: a previous run killed by a timeout/signal may have left it ON.
    (void)env->out->disable();
    return env;
}

} // namespace maya::hw
