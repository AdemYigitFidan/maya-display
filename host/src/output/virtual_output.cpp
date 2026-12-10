#include "virtual_output.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>

#include "log.hpp"

namespace maya {

namespace {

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

struct VirtualOutput::Impl {
    std::string connector, status_path, name;
    std::unique_ptr<IRandr> randr;
    std::chrono::milliseconds poll_interval, connect_timeout, mutter_grace;

    std::mutex mu; // guards last_mode, cb
    std::optional<Mode> last_mode;
    std::function<void(const Mode &)> cb;

    // Polls `pred(outputs)` via list_outputs until true or timeout; returns the last error/timeout.
    template <class Pred> Result<void> wait_for(std::chrono::milliseconds timeout, Pred pred) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            auto r = randr->list_outputs();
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

    // Seed the mode cache so the first real change fires the callback.
    auto r = impl->randr->list_outputs();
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

Result<void> VirtualOutput::enable() {
    Impl &d = *impl_;
    auto first = d.randr->list_outputs();
    if (!first.ok())
        return first.error();
    if (const OutputInfo *o = find_output(first.value(), d.name);
        o && o->connected && o->crtc_active)
        return Ok();

    if (auto w = write_sysfs(d.status_path, "on"); !w.ok())
        return w;

    if (auto w =
            d.wait_for(d.connect_timeout, [](const OutputInfo *o) { return o && o->connected; });
        !w.ok())
        return Err(w.error().code, "output " + d.name +
                                       " did not become connected after writing "
                                       "'on' to " +
                                       d.status_path + ": " + w.error().message);

    // Give Mutter a chance to configure the output itself.
    auto grace =
        d.wait_for(d.mutter_grace, [](const OutputInfo *o) { return o && o->crtc_active; });
    if (!grace.ok() && grace.error().code != ETIMEDOUT)
        return grace;
    std::optional<Mode> active;
    if (grace.ok()) {
        auto r = d.randr->list_outputs();
        if (r.ok())
            if (const OutputInfo *o = find_output(r.value(), d.name))
                active = o->current_mode;
        d.remember_mode(active);
        return Ok();
    }

    // Mutter did not configure it: place it to the right of eDP ourselves.
    auto r = d.randr->list_outputs();
    if (!r.ok())
        return r.error();
    const OutputInfo *self = find_output(r.value(), d.name);
    if (!self || !self->connected || self->modes.empty())
        return Err(ENODEV, "output " + d.name + " has no modes");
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
    MAYA_LOG(LogLevel::Info, kLog, "Mutter did not configure %s; enabling %ux%u at +%d+%d",
             d.name.c_str(), pick->width, pick->height, x, y);
    if (auto e = d.randr->enable_output(d.name, pick->id, x, y); !e.ok())
        return e;
    d.remember_mode(*pick);
    return Ok();
}

Result<void> VirtualOutput::disable() {
    Impl &d = *impl_;
    auto first = d.randr->list_outputs();
    if (!first.ok())
        return first.error();
    const OutputInfo *o = find_output(first.value(), d.name);
    bool active = o && o->crtc_active;
    bool conn = o && o->connected;
    if (!active && !conn)
        return Ok();
    // RandR off FIRST, then sysfs off. Never write "detect" (emulated sink stays attached).
    if (active)
        if (auto e = d.randr->disable_output(d.name); !e.ok())
            return e;
    d.remember_mode(std::nullopt);
    if (auto w = write_sysfs(d.status_path, "off"); !w.ok())
        return w;
    return d.wait_for(d.connect_timeout, [](const OutputInfo *x) { return !x || !x->connected; });
}

Result<std::vector<Mode>> VirtualOutput::modes() {
    auto r = impl_->randr->list_outputs();
    if (!r.ok())
        return r.error();
    const OutputInfo *o = find_output(r.value(), impl_->name);
    if (!o || !o->connected)
        return Err(ENODEV, "output " + impl_->name + " is not connected");
    return Ok(std::vector<Mode>(o->modes));
}

Result<Mode> VirtualOutput::current_mode() {
    auto r = impl_->randr->list_outputs();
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
