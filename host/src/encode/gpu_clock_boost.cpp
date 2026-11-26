#include "gpu_clock_boost.hpp"

#include <fcntl.h>
#include <libdrm/amdgpu.h>
#include <libdrm/amdgpu_drm.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

#include "clock.hpp"
#include "log.hpp"
#include "unique_fd.hpp"

namespace maya {

const char *to_string(BoostPath p) {
    switch (p) {
    case BoostPath::None:
        return "none";
    case BoostPath::StablePstate:
        return "stable_pstate";
    case BoostPath::Sysfs:
        return "sysfs";
    }
    return "?";
}

ClockBoost::ClockBoost(ClockBoost &&o) noexcept
    : path_(std::exchange(o.path_, BoostPath::None)), undo_(std::exchange(o.undo_, nullptr)),
      toggle_(std::exchange(o.toggle_, nullptr)), boosted_(std::exchange(o.boosted_, false)) {}

ClockBoost &ClockBoost::operator=(ClockBoost &&o) noexcept {
    if (this != &o) {
        release();
        path_ = std::exchange(o.path_, BoostPath::None);
        undo_ = std::exchange(o.undo_, nullptr);
        toggle_ = std::exchange(o.toggle_, nullptr);
        boosted_ = std::exchange(o.boosted_, false);
    }
    return *this;
}

void ClockBoost::release() {
    std::function<void()> u = std::exchange(undo_, nullptr);
    path_ = BoostPath::None;
    toggle_ = nullptr;
    boosted_ = false;
    if (u)
        u();
}

Result<void> ClockBoost::set_boost(bool on) {
    if (!toggle_)
        return Err(ENOTSUP, "boost is not toggleable");
    if (boosted_ == on)
        return Ok();
    auto r = toggle_(on);
    if (r.ok())
        boosted_ = on;
    return r;
}

ClockBoost ClockBoost::make_for_test(BoostPath path, std::function<void()> undo,
                                     std::function<Result<void>(bool)> toggle) {
    ClockBoost b;
    b.path_ = path;
    b.undo_ = std::move(undo);
    b.toggle_ = std::move(toggle);
    b.boosted_ = path != BoostPath::None;
    return b;
}

Result<int> parse_vclk_table(std::string_view table) {
    int best_idx = -1;
    long best_mhz = -1;
    size_t pos = 0;
    while (pos < table.size()) {
        size_t nl = table.find('\n', pos);
        std::string_view line = table.substr(pos, nl == std::string_view::npos ? nl : nl - pos);
        pos = nl == std::string_view::npos ? table.size() : nl + 1;
        const size_t colon = line.find(':');
        const size_t mhz = line.find("Mhz");
        if (colon == std::string_view::npos || mhz == std::string_view::npos || mhz < colon)
            continue;
        const std::string idx_s(line.substr(0, colon));
        const std::string mhz_s(line.substr(colon + 1, mhz - colon - 1));
        char *e1 = nullptr, *e2 = nullptr;
        const long idx = std::strtol(idx_s.c_str(), &e1, 10);
        const long val = std::strtol(mhz_s.c_str(), &e2, 10);
        if (e1 == idx_s.c_str() || e2 == mhz_s.c_str() || idx < 0)
            continue;
        if (val > best_mhz) {
            best_mhz = val;
            best_idx = static_cast<int>(idx);
        }
    }
    if (best_idx < 0)
        return Err(EINVAL, "pp_dpm_vclk: no 'N: <MHz>Mhz' entries");
    return Ok(best_idx);
}

namespace {

Result<void> write_file(const std::string &path, std::string_view data) {
    UniqueFd fd(::open(path.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC));
    if (!fd)
        return Err(errno, "open " + path + ": " + std::strerror(errno));
    const ssize_t n = ::write(fd.get(), data.data(), data.size());
    if (n < 0)
        return Err(errno, "write " + path + ": " + std::strerror(errno));
    if (static_cast<size_t>(n) != data.size())
        return Err(EIO, "short write to " + path);
    return Ok();
}

Result<std::string> read_file(const std::string &path) {
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd)
        return Err(errno, "open " + path + ": " + std::strerror(errno));
    std::string out;
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return Err(errno, "read " + path + ": " + std::strerror(errno));
        }
        if (n == 0)
            break;
        out.append(buf, static_cast<size_t>(n));
    }
    return Ok(std::move(out));
}

// Owns the amdgpu device + context; destruction lets the kernel restore the stable pstate.
struct PstateHold {
    UniqueFd fd;
    amdgpu_device_handle dev = nullptr;
    amdgpu_context_handle ctx = nullptr;
    PstateHold() = default;
    PstateHold(const PstateHold &) = delete;
    PstateHold &operator=(const PstateHold &) = delete;
    ~PstateHold() {
        if (ctx)
            amdgpu_cs_ctx_free(ctx);
        if (dev)
            amdgpu_device_deinitialize(dev);
    }
};

} // namespace

Result<ClockBoost> ClockBoost::acquire_stable_pstate(const std::string &render_node) {
    if (render_node.empty())
        return Err(ENODEV, "no render node");
    auto hold = std::make_shared<PstateHold>();
    hold->fd.reset(::open(render_node.c_str(), O_RDWR | O_CLOEXEC));
    if (!hold->fd)
        return Err(errno, "open " + render_node + ": " + std::strerror(errno));
    uint32_t maj = 0, min = 0;
    int r = amdgpu_device_initialize(hold->fd.get(), &maj, &min, &hold->dev);
    if (r != 0) {
        hold->dev = nullptr;
        return Err(-r, std::string("amdgpu_device_initialize: ") + std::strerror(-r));
    }
    r = amdgpu_cs_ctx_create(hold->dev, &hold->ctx);
    if (r != 0) {
        hold->ctx = nullptr;
        return Err(-r, std::string("amdgpu_cs_ctx_create: ") + std::strerror(-r));
    }
    uint32_t out = 0;
    r = amdgpu_cs_ctx_stable_pstate(hold->ctx, AMDGPU_CTX_OP_SET_STABLE_PSTATE,
                                    AMDGPU_CTX_STABLE_PSTATE_PEAK, &out);
    if (r != 0)
        return Err(-r, std::string("amdgpu_cs_ctx_stable_pstate(PEAK): ") + std::strerror(-r));
    // The context stays open until release(): dropping the last reference frees the context,
    // then the device, then closes the fd (the kernel restores the pstate at that point).
    auto toggle = [hold](bool on) -> Result<void> {
        uint32_t o = 0;
        const int rc = amdgpu_cs_ctx_stable_pstate(
            hold->ctx, AMDGPU_CTX_OP_SET_STABLE_PSTATE,
            on ? AMDGPU_CTX_STABLE_PSTATE_PEAK : AMDGPU_CTX_STABLE_PSTATE_NONE, &o);
        if (rc != 0)
            return Err(-rc, std::string("amdgpu_cs_ctx_stable_pstate: ") + std::strerror(-rc));
        return Ok();
    };
    return Ok(make_for_test(
        BoostPath::StablePstate, [hold]() mutable { hold.reset(); }, std::move(toggle)));
}

Result<ClockBoost> ClockBoost::acquire_sysfs(const std::string &device_dir) {
    const std::string level = device_dir + "/power_dpm_force_performance_level";
    const std::string vclk = device_dir + "/pp_dpm_vclk";
    auto table = read_file(vclk);
    if (!table.ok())
        return table.error();
    auto top = parse_vclk_table(table.value());
    if (!top.ok())
        return top.error();
    if (auto cur = read_file(level); cur.ok() && cur.value().rfind("manual", 0) == 0)
        MAYA_LOG(LogLevel::Warn, "boost",
                 "DPM level is already 'manual' (stale boost from a crashed process?)");
    if (auto w = write_file(level, "manual"); !w.ok())
        return w.error();
    if (auto w = write_file(vclk, std::to_string(top.value())); !w.ok()) {
        const Error e = w.error();
        // Never leave the GPU in manual on a partial failure.
        if (auto rb = write_file(level, "auto"); !rb.ok())
            MAYA_LOG(LogLevel::Error, "boost",
                     "rollback to 'auto' FAILED, GPU may stay in manual DPM: %s",
                     rb.error().message.c_str());
        return e;
    }
    return Ok(make_for_test(BoostPath::Sysfs, [level]() {
        if (auto w = write_file(level, "auto"); !w.ok())
            MAYA_LOG(LogLevel::Error, "boost", "restoring DPM level to auto failed: %s",
                     w.error().message.c_str());
    }));
}

Result<ClockBoost> choose_path(const std::function<Result<ClockBoost>()> &stable_pstate,
                               const std::function<Result<ClockBoost>()> &sysfs) {
    std::string why;
    if (stable_pstate) {
        auto r = stable_pstate();
        if (r.ok())
            return r;
        why = "stable_pstate: " + r.error().message;
        MAYA_LOG(LogLevel::Info, "boost", "%s", why.c_str());
    }
    if (sysfs) {
        auto r = sysfs();
        if (r.ok())
            return r;
        MAYA_LOG(LogLevel::Info, "boost", "sysfs: %s", r.error().message.c_str());
        why += "; sysfs: " + r.error().message;
    }
    MAYA_LOG(LogLevel::Warn, "boost", "no VCN clock boost available, default clocks (%s)",
             why.c_str());
    return Ok(ClockBoost());
}

namespace {
Result<ClockBoost> acquire_with(BoostPolicy policy, const std::string &node,
                                const std::string &sysfs_dir) {
    switch (policy) {
    case BoostPolicy::Off:
        return Ok(ClockBoost());
    case BoostPolicy::StablePstateOnly:
        return ClockBoost::acquire_stable_pstate(node);
    case BoostPolicy::SysfsOnly:
        return ClockBoost::acquire_sysfs(sysfs_dir);
    case BoostPolicy::Auto:
        break;
    }
    return choose_path([&]() { return ClockBoost::acquire_stable_pstate(node); },
                       [&]() { return ClockBoost::acquire_sysfs(sysfs_dir); });
}
} // namespace

Result<ClockBoost> ClockBoost::acquire(const DrmDevice &dev, BoostPolicy policy) {
    return acquire_with(policy, dev.render_node_path(), dev.sysfs_card_path() + "/device");
}

ClockBoostGovernor::ClockBoostGovernor(Acquire acquire) : acquire_(std::move(acquire)) {}

ClockBoostGovernor::ClockBoostGovernor(const DrmDevice &dev, BoostPolicy policy)
    : acquire_([node = dev.render_node_path(), dir = dev.sysfs_card_path() + "/device", policy]() {
          return acquire_with(policy, node, dir);
      }) {}

void ClockBoostGovernor::on_state_change(PacerState s) {
    const uint64_t t0 = now_us();
    if (s == PacerState::Idle) {
        if (boost_.path() == BoostPath::None)
            return;
        if (boost_.toggleable()) {
            if (auto r = boost_.set_boost(false); !r.ok())
                MAYA_LOG(LogLevel::Warn, "boost", "clock boost toggle off failed: %s",
                         r.error().message.c_str());
        } else {
            boost_.release();
        }
        last_toggle_us_ = now_us() - t0;
        MAYA_LOG(LogLevel::Debug, "boost", "idle: boost dropped in %llu us",
                 static_cast<unsigned long long>(last_toggle_us_));
        return;
    }
    if (boost_.boosted())
        return;
    if (boost_.path() != BoostPath::None) { // kept-open boost, currently off
        if (auto r = boost_.set_boost(true); !r.ok()) {
            if (throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log) {
                ++logged_failures_;
                MAYA_LOG(LogLevel::Warn, "boost", "clock boost toggle on failed: %s",
                         r.error().message.c_str());
            }
            return;
        }
        (void)throttle_.on_success();
        last_toggle_us_ = now_us() - t0;
        MAYA_LOG(LogLevel::Debug, "boost", "active: boost toggled on in %llu us",
                 static_cast<unsigned long long>(last_toggle_us_));
        return;
    }
    auto r = acquire_ ? acquire_() : Result<ClockBoost>(Err(EINVAL, "no acquire function"));
    if (!r.ok()) {
        if (throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log) {
            ++logged_failures_;
            MAYA_LOG(LogLevel::Warn, "boost", "clock boost acquire failed: %s",
                     r.error().message.c_str());
        }
        return;
    }
    (void)throttle_.on_success();
    boost_ = std::move(r).value();
    last_toggle_us_ = now_us() - t0;
    MAYA_LOG(LogLevel::Debug, "boost", "active: boost acquired (%s) in %llu us",
             to_string(boost_.path()), static_cast<unsigned long long>(last_toggle_us_));
}

} // namespace maya
