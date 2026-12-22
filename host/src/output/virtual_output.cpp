#include "virtual_output.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>

#include "clock.hpp"
#include "log.hpp"
#include "output_stamp.hpp"

namespace maya {

namespace {

using namespace std::chrono_literals;

constexpr const char *kLog = "virtual_output";

bool same_mode(const Mode &a, const Mode &b) {
    return a.id == b.id && a.width == b.width && a.height == b.height;
}

const OutputInfo *find_output(const std::vector<OutputInfo> &v, std::string_view name) {
    for (const auto &o : v)
        if (o.name == name)
            return &o;
    return nullptr;
}

// Single write(2) of `text` to a sysfs attribute.
Result<void> write_sysfs(const std::string &path, std::string_view text) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        int e = errno;
        std::string msg = "cannot open " + path + " for writing: " + std::strerror(e);
        if (e == EACCES || e == EPERM)
            msg += " (install host/packaging/udev/70-maya-mirror.rules and add the user to the "
                   "'video' group, then log in again)";
        return Err(e, std::move(msg));
    }
    ssize_t n = ::write(fd, text.data(), text.size());
    int e = errno;
    ::close(fd);
    if (n != static_cast<ssize_t>(text.size()))
        return Err(n < 0 ? e : EIO, "write '" + std::string(text) + "' to " + path +
                                        " failed: " + (n < 0 ? std::strerror(e) : "short write"));
    return Ok();
}

} // namespace

std::string randr_name_for(std::string_view drm_name) {
    constexpr std::string_view prefix = "DP-";
    if (drm_name.size() <= prefix.size() || drm_name.substr(0, prefix.size()) != prefix)
        return "";
    unsigned n = 0;
    for (char c : drm_name.substr(prefix.size())) {
        if (c < '0' || c > '9' || n > 10000)
            return "";
        n = n * 10 + static_cast<unsigned>(c - '0');
    }
    if (n == 0)
        return "";
    return "DisplayPort-" + std::to_string(n - 1);
}

uint64_t cooldown_remaining_us(std::optional<uint64_t> last_disable_us, uint64_t now_us,
                               uint64_t gap_us) {
    if (!last_disable_us || now_us < *last_disable_us)
        return last_disable_us ? gap_us : 0; // clock went backwards: wait the full gap
    const uint64_t elapsed = now_us - *last_disable_us;
    return elapsed >= gap_us ? 0 : gap_us - elapsed;
}

struct VirtualOutput::Impl {
    std::string connector, status_path, name;
    std::unique_ptr<IRandr> randr;
    std::unique_ptr<IDisplayConfig> dc; // null: RandR fallback
    uint32_t wanted_w = 0, wanted_h = 0;
    std::chrono::milliseconds poll_interval, connect_timeout, mutter_grace, activate_timeout,
        cooldown, min_enabled;
    std::string stamp_dir;

    std::mutex mu; // guards last_mode, cb, last_disable_us
    std::optional<Mode> last_mode;
    std::function<void(const Mode &)> cb;
    std::optional<uint64_t> last_disable_us, last_enable_us, last_touch_us; // CLOCK_BOOTTIME us

    // Sleeps in <= 50 ms steps; false when `stop` was raised.
    static bool sleep_stop_aware(std::chrono::milliseconds total, const std::atomic<bool> *stop) {
        auto deadline = std::chrono::steady_clock::now() + total;
        for (;;) {
            if (stop && stop->load(std::memory_order_relaxed))
                return false;
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
                return true;
            std::this_thread::sleep_for(
                std::min<std::chrono::steady_clock::duration>(deadline - now, 50ms));
        }
    }

    // Polls `pred(output)` via the NON-probing list_outputs_current() until true or timeout.
    // Never call the probing list_outputs() in a loop (it re-reads DDC, ~2 s on the unattached DP).
    template <class Pred>
    Result<void> wait_current(std::chrono::milliseconds timeout, Pred pred,
                              const std::atomic<bool> *stop = nullptr) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            if (stop && stop->load(std::memory_order_relaxed))
                return Err(ECANCELED, "cancelled while waiting for output " + name);
            auto r = randr->list_outputs_current();
            if (!r.ok())
                return r.error();
            if (pred(find_output(r.value(), name)))
                return Ok();
            if (std::chrono::steady_clock::now() >= deadline)
                return Err(ETIMEDOUT, "timed out waiting for output " + name);
            std::this_thread::sleep_for(poll_interval);
        }
    }

    void remember_mode(const std::optional<Mode> &m) {
        std::lock_guard<std::mutex> lk(mu);
        last_mode = m;
    }

    std::optional<Mode> active_mode(const std::vector<OutputInfo> &v) {
        const OutputInfo *o = find_output(v, name);
        if (o && o->connected && o->crtc_active)
            return o->current_mode;
        return std::nullopt;
    }

    // Waits until `gap` has passed since the newer of the in-instance and the persisted stamp.
    Result<void> wait_gap(const char *stamp_name, std::optional<uint64_t> in_instance,
                          std::chrono::milliseconds gap, const char *what,
                          const std::atomic<bool> *stop) {
        const uint64_t now = boottime_us();
        std::optional<uint64_t> last = in_instance;
        if (auto p = read_stamp(stamp_dir, stamp_name, now))
            last = last ? std::max(*last, *p) : *p;
        const uint64_t gap_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(gap).count());
        const uint64_t rem = cooldown_remaining_us(last, now, gap_us);
        if (rem == 0)
            return Ok();
        MAYA_LOG(LogLevel::Info, kLog, "%s: waiting %llu ms", what,
                 static_cast<unsigned long long>(rem / 1000));
        if (!sleep_stop_aware(std::chrono::milliseconds(rem / 1000 + 1), stop))
            return Err(ECANCELED, std::string("cancelled during: ") + what);
        return Ok();
    }

    Result<void> wait_cooldown(const std::atomic<bool> *stop) {
        std::optional<uint64_t> last;
        {
            std::lock_guard<std::mutex> lk(mu);
            last = last_disable_us;
        }
        return wait_gap(kStampLastDisable, last, cooldown,
                        "re-enable cooldown after the last disable", stop);
    }

    // Waits until min_enabled has passed since the latest enable/touch stamp (in-instance or
    // persisted), whether or not the CRTC is active yet: Mutter may still be configuring it.
    Result<void> wait_min_enabled() {
        std::optional<uint64_t> last;
        {
            std::lock_guard<std::mutex> lk(mu);
            last = last_enable_us;
            if (last_touch_us)
                last = last ? std::max(*last, *last_touch_us) : *last_touch_us;
        }
        const uint64_t now = boottime_us();
        if (auto p = read_stamp(stamp_dir, kStampLastTouch, now))
            last = last ? std::max(*last, *p) : *p;
        return wait_gap(kStampLastEnable, last, min_enabled,
                        "Mutter is still configuring the output (minimum enabled time)", nullptr);
    }

    void write_stamp_logged(const char *name, uint64_t t) {
        if (!write_stamp(stamp_dir, name, t) && !stamp_warned.exchange(true))
            MAYA_LOG(LogLevel::Warn, kLog,
                     "cannot persist stamp %s in '%s': the cross-process cooldown guard is "
                     "inactive (XDG_RUNTIME_DIR unset or not writable)",
                     name, stamp_dir.c_str());
    }
    std::atomic<bool> stamp_warned{false};

    void stamp_touch() {
        const uint64_t t = boottime_us();
        {
            std::lock_guard<std::mutex> lk(mu);
            last_touch_us = t;
        }
        write_stamp_logged(kStampLastTouch, t);
    }

    void stamp_enable() {
        const uint64_t t = boottime_us();
        {
            std::lock_guard<std::mutex> lk(mu);
            last_enable_us = t;
        }
        write_stamp_logged(kStampLastEnable, t);
    }

    void stamp_disable() {
        const uint64_t t = boottime_us();
        {
            std::lock_guard<std::mutex> lk(mu);
            last_disable_us = t;
        }
        write_stamp_logged(kStampLastDisable, t);
    }

    // Applies a Mutter config built from a FRESH state, up to 3 attempts (a stale serial or a
    // concurrent change makes Apply fail). `build` returns nullopt when there is nothing to do.
    // ENOTCONN in the result means D-Bus itself is unavailable.
    template <class Build> Result<void> mutter_apply(Build build) {
        Error last{EIO, "no attempt"};
        for (int attempt = 0; attempt < 3; ++attempt) {
            auto st = dc->get_current_state();
            if (!st.ok())
                return st.error();
            auto cfg = build(st.value());
            if (!cfg.ok())
                return cfg.error();
            if (!cfg.value())
                return Ok();
            auto ap = dc->apply(st.value().serial, *cfg.value());
            if (ap.ok())
                return Ok();
            if (ap.error().code == ENOTCONN)
                return ap;
            last = ap.error();
            MAYA_LOG(LogLevel::Warn, kLog, "Mutter apply rejected (%s); re-reading state (%d/3)",
                     last.message.c_str(), attempt + 1);
        }
        return last;
    }

    Result<void> enable_mutter(const std::atomic<bool> *stop) {
        // Poll Mutter (non-probing D-Bus read) until it lists the connector.
        const auto deadline = std::chrono::steady_clock::now() + connect_timeout;
        for (int attempt = 0; attempt < 3; ++attempt) {
            DcState st;
            for (;;) {
                if (stop && stop->load(std::memory_order_relaxed))
                    return Err(ECANCELED, "cancelled while waiting for Mutter to list " + name);
                auto r = dc->get_current_state();
                if (!r.ok())
                    return r.error();
                if (state_has_monitor(r.value(), name)) {
                    st = std::move(r).value();
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline)
                    return Err(ETIMEDOUT, "Mutter did not list " + name +
                                              " after writing 'on' to " + status_path);
                std::this_thread::sleep_for(poll_interval);
            }
            if (state_has_logical(st, name)) {
                MAYA_LOG(LogLevel::Info, kLog, "Mutter enabled %s by itself", name.c_str());
                break;
            }
            auto cfg = build_enable_config(st, name, wanted_w, wanted_h);
            if (!cfg.ok())
                return cfg.error();
            MAYA_LOG(LogLevel::Info, kLog,
                     "Mutter ApplyMonitorsConfig: adding %s right of the "
                     "existing monitors",
                     name.c_str());
            auto ap = dc->apply(st.serial, cfg.value());
            if (ap.ok())
                break;
            if (attempt == 2)
                return ap;
            MAYA_LOG(LogLevel::Warn, kLog,
                     "Mutter apply failed (%s); re-reading state and retrying",
                     ap.error().message.c_str());
        }
        auto w = wait_current(
            activate_timeout,
            [](const OutputInfo *o) {
                return o && o->connected && o->crtc_active && o->current_mode;
            },
            stop);
        if (!w.ok())
            return Err(w.error().code, "output " + name +
                                           " has no active mode after the Mutter "
                                           "configuration: " +
                                           w.error().message);
        auto r = randr->list_outputs_current();
        if (r.ok())
            remember_mode(active_mode(r.value()));
        return Ok();
    }

    Result<void> enable_randr(const std::atomic<bool> *stop) {
        if (auto w = wait_current(
                connect_timeout, [](const OutputInfo *o) { return o && o->connected; }, stop);
            !w.ok())
            return Err(w.error().code, "output " + name +
                                           " did not become connected after writing 'on' to " +
                                           status_path + ": " + w.error().message);
        // Give the desktop a chance to configure the output itself.
        auto grace = wait_current(
            mutter_grace, [](const OutputInfo *o) { return o && o->crtc_active; }, stop);
        if (!grace.ok() && grace.error().code != ETIMEDOUT)
            return grace;
        auto r = randr->list_outputs_current();
        if (!r.ok())
            return r.error();
        if (grace.ok()) {
            remember_mode(active_mode(r.value()));
            return Ok();
        }
        // Not configured: place it to the right of eDP ourselves.
        const OutputInfo *self = find_output(r.value(), name);
        if (!self || !self->connected || self->modes.empty())
            return Err(ENODEV, "output " + name + " has no modes");
        const OutputInfo *edp = nullptr;
        for (const auto &o : r.value())
            if (o.name.rfind("eDP", 0) == 0 && o.crtc_active) {
                edp = &o;
                break;
            }
        int32_t x = 0, y = 0;
        if (edp) {
            x = edp->x + (edp->current_mode ? edp->current_mode->width : 0);
            y = edp->y;
        }
        const Mode *pick = &self->modes.front();
        for (const auto &m : self->modes)
            if (m.preferred) {
                pick = &m;
                break;
            }
        MAYA_LOG(LogLevel::Info, kLog, "RandR fallback: enabling %s %ux%u at +%d+%d", name.c_str(),
                 pick->width, pick->height, x, y);
        if (auto e = randr->enable_output(name, pick->id, x, y); !e.ok())
            return e;
        remember_mode(*pick);
        return Ok();
    }
};

VirtualOutput::VirtualOutput(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
VirtualOutput::VirtualOutput(VirtualOutput &&) noexcept = default;
VirtualOutput &VirtualOutput::operator=(VirtualOutput &&) noexcept = default;
VirtualOutput::~VirtualOutput() = default;

Result<VirtualOutput> VirtualOutput::create(const Config &cfg, DrmDevice &drm,
                                            xcb_connection_t *conn) {
    VirtualOutputDeps deps;
    deps.connector = cfg.connector.empty() ? drm.connector_name() : cfg.connector;
    deps.status_path = drm.sysfs_card_path() + "-" + deps.connector + "/status";
    deps.randr = make_xcb_randr(conn);
    deps.stamp_dir = default_stamp_dir();
    auto dc = make_mutter_display_config();
    if (dc.ok())
        deps.display_config = std::move(dc).value();
    else
        MAYA_LOG(LogLevel::Warn, kLog,
                 "Mutter DisplayConfig unavailable (%s); using the RandR fallback",
                 dc.error().message.c_str());
    return create(std::move(deps));
}

Result<VirtualOutput> VirtualOutput::create(VirtualOutputDeps deps) {
    std::string name = randr_name_for(deps.connector);
    if (name.empty())
        return Err(EINVAL, "connector '" + deps.connector + "' has no RandR name mapping");
    if (!deps.randr)
        return Err(EINVAL, "VirtualOutputDeps.randr is null");
    auto impl = std::make_unique<Impl>();
    impl->connector = std::move(deps.connector);
    impl->status_path = std::move(deps.status_path);
    impl->name = std::move(name);
    impl->randr = std::move(deps.randr);
    impl->poll_interval = deps.poll_interval;
    impl->connect_timeout = deps.connect_timeout;
    impl->mutter_grace = deps.mutter_grace;
    impl->activate_timeout = deps.activate_timeout;
    impl->cooldown = deps.cooldown;
    impl->min_enabled = deps.min_enabled;
    impl->stamp_dir = std::move(deps.stamp_dir);
    impl->dc = std::move(deps.display_config);
    impl->wanted_w = deps.wanted_width;
    impl->wanted_h = deps.wanted_height;

    // Seed the mode cache so the first real change fires the callback (non-probing).
    auto r = impl->randr->list_outputs_current();
    if (r.ok()) {
        const OutputInfo *o = find_output(r.value(), impl->name);
        if (o && o->connected && o->crtc_active)
            impl->last_mode = o->current_mode;
    }
    return VirtualOutput(std::move(impl));
}

std::string VirtualOutput::randr_name() const { return impl_->name; }

bool VirtualOutput::connected() const {
    int fd = ::open(impl_->status_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[32];
    ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0)
        return false;
    std::string_view s(buf, static_cast<size_t>(n));
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.remove_suffix(1);
    return s == "connected";
}

Result<void> VirtualOutput::enable(const std::atomic<bool> *stop) {
    bool wrote_on = false;
    auto r = enable_impl(stop, wrote_on);
    if (r.ok()) {
        if (wrote_on)
            impl_->stamp_enable(); // the CRTC is active now: start the minimum-enabled clock
        return r;
    }
    if (wrote_on) {
        // Never leave a half-enabled forced output behind: run the normal disable sequence
        // (min-enabled wait, Mutter off, sysfs off, one probe, cooldown stamp).
        MAYA_LOG(LogLevel::Warn, kLog, "enable failed (%s); rolling the output back",
                 r.error().message.c_str());
        if (auto e = disable_impl(true); !e.ok())
            MAYA_LOG(LogLevel::Error, kLog, "rollback disable failed: %s",
                     e.error().message.c_str());
    }
    return r;
}

Result<void> VirtualOutput::enable_impl(const std::atomic<bool> *stop, bool &wrote_on) {
    Impl &d = *impl_;
    auto first = d.randr->list_outputs_current();
    if (!first.ok())
        return first.error();
    if (const OutputInfo *o = find_output(first.value(), d.name);
        o && o->connected && o->crtc_active)
        return Ok();

    if (auto c = d.wait_cooldown(stop); !c.ok())
        return c;
    if (auto w = write_sysfs(d.status_path, "on"); !w.ok())
        return w;
    wrote_on = true;
    d.stamp_touch();
    if (!d.dc)
        MAYA_LOG(LogLevel::Warn, kLog, "no Mutter DisplayConfig: RandR fallback enable path");

    // The ONE probing call per enable: X only notices the output after an explicit re-probe
    // (~2 s, DDC/AUX timeouts). Everything after this polls non-probing sources.
    if (auto p = d.randr->list_outputs(); !p.ok())
        return p.error();

    return d.dc ? d.enable_mutter(stop) : d.enable_randr(stop);
}

Result<void> VirtualOutput::disable() { return disable_impl(false); }

Result<void> VirtualOutput::disable_impl(bool force) {
    Impl &d = *impl_;
    auto first = d.randr->list_outputs_current();
    if (!first.ok())
        return first.error();
    const OutputInfo *o = find_output(first.value(), d.name);
    bool active = o && o->crtc_active;
    bool conn = o && o->connected;
    if (!active && !conn && !force)
        return Ok();
    // Even when connected but not active (yet): Mutter may still be configuring the output.
    if (auto w = d.wait_min_enabled(); !w.ok())
        return w;
    // Read again: the CRTC can have become active during the wait.
    auto now = d.randr->list_outputs_current();
    if (!now.ok())
        return now.error();
    o = find_output(now.value(), d.name);
    active = o && o->crtc_active;
    // Desktop/RandR off FIRST, then sysfs off. Never write "detect" (emulated sink stays attached).
    // Mutter is asked whenever it is there: it can hold the logical monitor while the CRTC is
    // inactive, and sysfs off would then pull a configured monitor out from under it.
    bool removed = false;
    if (d.dc || active) {
        bool need_randr = !d.dc;
        if (d.dc) {
            auto r = d.mutter_apply(
                [&](const DcState &st) -> Result<std::optional<std::vector<DcApplyLogical>>> {
                    removed = state_has_logical(st, d.name);
                    if (!removed)
                        return Ok(std::optional<std::vector<DcApplyLogical>>{});
                    auto cfg = build_disable_config(st, d.name);
                    if (!cfg.ok())
                        return cfg.error();
                    return Ok(std::optional<std::vector<DcApplyLogical>>(std::move(cfg).value()));
                });
            if (!r.ok()) {
                if (r.error().code == ENOTCONN) {
                    MAYA_LOG(LogLevel::Warn, kLog, "D-Bus unavailable (%s); RandR off fallback",
                             r.error().message.c_str());
                    need_randr = active;
                } else {
                    // Mutter is healthy but refused: never modeset behind its back.
                    MAYA_LOG(LogLevel::Error, kLog,
                             "Mutter refused to disable %s (%s); continuing to sysfs off",
                             d.name.c_str(), r.error().message.c_str());
                }
            }
        }
        if (need_randr)
            if (auto e = d.randr->disable_output(d.name); !e.ok())
                return e;
        if (active || removed) {
            auto w = d.wait_current(d.activate_timeout,
                                    [](const OutputInfo *x) { return !x || !x->crtc_active; });
            if (!w.ok())
                MAYA_LOG(LogLevel::Warn, kLog, "%s", w.error().message.c_str());
        }
    }
    d.remember_mode(std::nullopt);
    if (auto w = write_sysfs(d.status_path, "off"); !w.ok())
        return w;
    // One probing call so Mutter/X notice the removal.
    if (auto p = d.randr->list_outputs(); !p.ok())
        MAYA_LOG(LogLevel::Warn, kLog, "probe after disable: %s", p.error().message.c_str());
    d.stamp_disable();
    return Ok();
}

Result<void> VirtualOutput::set_mode(uint32_t w, uint32_t h) {
    Impl &d = *impl_;
    if (auto cur = current_mode(); cur.ok() && cur.value().width == w && cur.value().height == h)
        return Ok();
    bool need_randr = !d.dc;
    if (d.dc) {
        auto r = d.mutter_apply(
            [&](const DcState &st) -> Result<std::optional<std::vector<DcApplyLogical>>> {
                auto cfg = build_set_mode_config(st, d.name, w, h);
                if (!cfg.ok())
                    return cfg.error();
                return Ok(std::optional<std::vector<DcApplyLogical>>(std::move(cfg).value()));
            });
        if (!r.ok()) {
            if (r.error().code != ENOTCONN)
                return r.error();
            MAYA_LOG(LogLevel::Warn, kLog, "D-Bus unavailable (%s); RandR set_mode fallback",
                     r.error().message.c_str());
            need_randr = true;
        }
    }
    if (need_randr) {
        auto outs = d.randr->list_outputs_current();
        if (!outs.ok())
            return outs.error();
        const OutputInfo *o = find_output(outs.value(), d.name);
        if (!o || !o->connected)
            return Err(ENODEV, "output " + d.name + " is not connected");
        const Mode *pick = nullptr;
        for (const auto &m : o->modes)
            if (m.width == w && m.height == h) {
                pick = &m;
                break;
            }
        if (!pick)
            return Err(ENOENT, "mode " + std::to_string(w) + "x" + std::to_string(h) +
                                   " is not offered by " + d.name);
        if (auto e = d.randr->enable_output(d.name, pick->id, o->x, o->y); !e.ok())
            return e;
    }
    auto wr = d.wait_current(d.activate_timeout, [&](const OutputInfo *o) {
        return o && o->crtc_active && o->current_mode && o->current_mode->width == w &&
               o->current_mode->height == h;
    });
    if (!wr.ok())
        return Err(wr.error().code, "mode switch to " + std::to_string(w) + "x" +
                                        std::to_string(h) +
                                        " did not take effect: " + wr.error().message);
    refresh_mode();
    return Ok();
}

Result<std::vector<Mode>> VirtualOutput::modes() {
    auto r = impl_->randr->list_outputs_current();
    if (!r.ok())
        return r.error();
    const OutputInfo *o = find_output(r.value(), impl_->name);
    if (!o || !o->connected)
        return Err(ENODEV, "output " + impl_->name + " is not connected");
    return Ok(std::vector<Mode>(o->modes));
}

Result<Mode> VirtualOutput::current_mode() {
    auto r = impl_->randr->list_outputs_current();
    if (!r.ok())
        return r.error();
    const OutputInfo *o = find_output(r.value(), impl_->name);
    if (!o || !o->connected)
        return Err(ENODEV, "output " + impl_->name + " is not connected");
    if (!o->crtc_active || !o->current_mode)
        return Err(ENODEV, "output " + impl_->name + " has no active mode");
    return Ok(Mode(*o->current_mode));
}

Result<void> VirtualOutput::set_tearfree(bool on) {
    return impl_->randr->set_enum_property(impl_->name, "TearFree", on ? "on" : "off");
}

void VirtualOutput::set_mode_change_callback(std::function<void(const Mode &)> cb) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cb = std::move(cb);
}

bool VirtualOutput::event_relevant(const xcb_generic_event_t &ev) const {
    const Impl &d = *impl_;
    auto who = d.randr->output_changed(ev);
    return who && (*who == d.name || *who == "*");
}

void VirtualOutput::refresh_mode() {
    Impl &d = *impl_;
    auto r = d.randr->list_outputs_current();
    if (!r.ok())
        return;
    const OutputInfo *o = find_output(r.value(), d.name);
    std::optional<Mode> now;
    if (o && o->connected && o->crtc_active)
        now = o->current_mode;

    std::function<void(const Mode &)> cb;
    bool fire = false;
    {
        std::lock_guard<std::mutex> lk(d.mu);
        fire = now && (!d.last_mode || !same_mode(*now, *d.last_mode));
        d.last_mode = now;
        if (fire)
            cb = d.cb;
    }
    if (fire && cb)
        cb(*now);
}

void VirtualOutput::on_randr_event(const xcb_generic_event_t &ev) {
    if (event_relevant(ev))
        refresh_mode();
}

} // namespace maya
