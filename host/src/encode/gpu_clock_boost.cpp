#include "gpu_clock_boost.hpp"

#include <fcntl.h>
#include <libdrm/amdgpu.h>
#include <libdrm/amdgpu_drm.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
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

const char *to_string(PstateLevel l) {
    switch (l) {
    case PstateLevel::MinSclk:
        return "MIN_SCLK";
    case PstateLevel::Standard:
        return "STANDARD";
    case PstateLevel::Peak:
        return "PEAK";
    }
    return "?";
}

Result<PstateLevel> choose_pstate_level(PstateLevel requested,
                                        const std::function<Result<void>(PstateLevel)> &try_level) {
    auto r = try_level(requested);
    if (r.ok())
        return Ok(requested);
    if (requested != PstateLevel::MinSclk)
        return r.error();
    MAYA_LOG(LogLevel::Info, "boost", "stable_pstate MIN_SCLK rejected (%s), trying STANDARD",
             r.error().message.c_str());
    auto r2 = try_level(PstateLevel::Standard);
    if (r2.ok())
        return Ok(PstateLevel::Standard);
    return r2.error();
}

ClockBoost::ClockBoost(ClockBoost &&o) noexcept
    : path_(std::exchange(o.path_, BoostPath::None)), undo_(std::exchange(o.undo_, nullptr)),
      toggle_(std::exchange(o.toggle_, nullptr)), boosted_(std::exchange(o.boosted_, false)),
      level_(o.level_) {}

ClockBoost &ClockBoost::operator=(ClockBoost &&o) noexcept {
    if (this != &o) {
        release();
        path_ = std::exchange(o.path_, BoostPath::None);
        undo_ = std::exchange(o.undo_, nullptr);
        toggle_ = std::exchange(o.toggle_, nullptr);
        boosted_ = std::exchange(o.boosted_, false);
        level_ = o.level_;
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
                                     std::function<Result<void>(bool)> toggle, PstateLevel level) {
    ClockBoost b;
    b.path_ = path;
    b.level_ = level;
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

namespace {
uint32_t pstate_flag(PstateLevel l) {
    switch (l) {
    case PstateLevel::MinSclk:
        return AMDGPU_CTX_STABLE_PSTATE_MIN_SCLK;
    case PstateLevel::Standard:
        return AMDGPU_CTX_STABLE_PSTATE_STANDARD;
    case PstateLevel::Peak:
        return AMDGPU_CTX_STABLE_PSTATE_PEAK;
    }
    return AMDGPU_CTX_STABLE_PSTATE_NONE;
}
} // namespace

Result<ClockBoost> ClockBoost::acquire_stable_pstate(const std::string &render_node,
                                                     PstateLevel level) {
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
    auto set_flag = [hold](uint32_t flag) -> Result<void> {
        uint32_t o = 0;
        const int rc =
            amdgpu_cs_ctx_stable_pstate(hold->ctx, AMDGPU_CTX_OP_SET_STABLE_PSTATE, flag, &o);
        if (rc != 0)
            return Err(-rc, std::string("amdgpu_cs_ctx_stable_pstate: ") + std::strerror(-rc));
        return Ok();
    };
    auto used = choose_pstate_level(level, [&](PstateLevel l) { return set_flag(pstate_flag(l)); });
    if (!used.ok())
        return used.error();
    const PstateLevel lvl = used.value();
    // The context stays open until release(): dropping the last reference frees the context,
    // then the device, then closes the fd (the kernel restores the pstate at that point).
    auto toggle = [set_flag, lvl](bool on) -> Result<void> {
        return set_flag(on ? pstate_flag(lvl) : AMDGPU_CTX_STABLE_PSTATE_NONE);
    };
    return Ok(make_for_test(
        BoostPath::StablePstate, [hold]() mutable { hold.reset(); }, std::move(toggle), lvl));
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
Result<ClockBoost> acquire_with(BoostPolicy policy, PstateLevel level, const std::string &node,
                                const std::string &sysfs_dir) {
    switch (policy) {
    case BoostPolicy::Off:
        return Ok(ClockBoost());
    case BoostPolicy::StablePstateOnly:
        return ClockBoost::acquire_stable_pstate(node, level);
    case BoostPolicy::SysfsOnly:
        return ClockBoost::acquire_sysfs(sysfs_dir);
    case BoostPolicy::Auto:
        break;
    }
    return choose_path([&]() { return ClockBoost::acquire_stable_pstate(node, level); },
                       [&]() { return ClockBoost::acquire_sysfs(sysfs_dir); });
}
} // namespace

Result<ClockBoost> ClockBoost::acquire(const DrmDevice &dev, BoostPolicy policy,
                                       PstateLevel level) {
    return acquire_with(policy, level, dev.render_node_path(), dev.sysfs_card_path() + "/device");
}

bool ReleaseHysteresis::on_state(PacerState s, uint64_t now_us) {
    if (s == PacerState::Active) {
        const bool changed = !want_ || idle_;
        want_ = true;
        idle_ = false;
        return changed;
    }
    if (!want_ || idle_)
        return false;
    idle_ = true;
    idle_since_ = now_us;
    return true;
}

bool ReleaseHysteresis::want_boost(uint64_t now_us) {
    if (want_ && idle_ && now_us - idle_since_ >= hold_us_) {
        want_ = false;
        idle_ = false;
    }
    return want_;
}

std::optional<uint64_t> ReleaseHysteresis::time_to_release(uint64_t now_us) const {
    if (!want_ || !idle_)
        return std::nullopt;
    const uint64_t elapsed = now_us - idle_since_;
    return elapsed >= hold_us_ ? 0 : hold_us_ - elapsed;
}

ClockBoostGovernor::ClockBoostGovernor(Acquire acquire, Options opt)
    : acquire_(std::move(acquire)), clock_(opt.clock ? std::move(opt.clock) : now_us),
      hyst_(opt.release_hold_us) {
    thread_ = std::thread([this] { run(); });
}

ClockBoostGovernor::ClockBoostGovernor(const DrmDevice &dev, BoostPolicy policy, PstateLevel level)
    : ClockBoostGovernor([node = dev.render_node_path(), dir = dev.sysfs_card_path() + "/device",
                          policy, level]() { return acquire_with(policy, level, node, dir); },
                         Options{}) {}

ClockBoostGovernor::~ClockBoostGovernor() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable())
        thread_.join();
}

void ClockBoostGovernor::on_state_change(PacerState s) {
    const uint64_t now = clock_();
    bool wake;
    {
        std::lock_guard<std::mutex> lk(m_);
        wake = hyst_.on_state(s, now);
        // A failed apply is retried on the next Active notification.
        if (s == PacerState::Active && failed_) {
            failed_ = false;
            applied_want_ = false;
            wake = true;
        }
    }
    if (wake)
        cv_.notify_one();
}

void ClockBoostGovernor::run() {
    // Per-thread nice on Linux (tid); never a real-time policy. Failure is harmless.
    (void)::setpriority(PRIO_PROCESS, static_cast<id_t>(::syscall(SYS_gettid)), 5);
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        const uint64_t now = clock_();
        const bool want = hyst_.want_boost(now);
        if (want != applied_want_) {
            lk.unlock();
            const bool ok = apply(want);
            lk.lock();
            applied_want_ = want;
            failed_ = !ok; // retried on the next Active notification
            continue;
        }
        if (auto t = hyst_.time_to_release(now)) {
            // Re-evaluate at least every 50 ms so an injected clock is honoured.
            cv_.wait_for(lk, std::chrono::microseconds(std::min<uint64_t>(*t, 50'000)));
        } else {
            cv_.wait(lk);
        }
    }
    lk.unlock();
    boost_.release();
    active_path_.store(BoostPath::None, std::memory_order_relaxed);
}

// Helper thread only. Never called with m_ held.
bool ClockBoostGovernor::apply(bool want) {
    const uint64_t t0 = now_us();
    auto fail = [&](const char *what, const Error &e) {
        if (throttle_.on_failure(now_us()) == LogThrottle::Verdict::Log) {
            logged_failures_.fetch_add(1, std::memory_order_relaxed);
            MAYA_LOG(LogLevel::Warn, "boost", "clock boost %s failed: %s", what, e.message.c_str());
        }
    };
    auto publish = [&]() {
        active_path_.store(boost_.boosted() ? boost_.path() : BoostPath::None,
                           std::memory_order_relaxed);
        level_.store(boost_.level(), std::memory_order_relaxed);
        last_toggle_us_.store(now_us() - t0, std::memory_order_relaxed);
    };
    if (!want) {
        if (boost_.path() == BoostPath::None)
            return true;
        if (boost_.toggleable()) {
            if (auto r = boost_.set_boost(false); !r.ok()) {
                fail("toggle off", r.error());
                return false;
            }
        } else {
            boost_.release();
        }
        publish();
        MAYA_LOG(LogLevel::Debug, "boost", "idle: boost dropped in %llu us",
                 static_cast<unsigned long long>(last_toggle_us_.load()));
        return true;
    }
    if (boost_.boosted())
        return true;
    if (boost_.path() != BoostPath::None) { // kept-open boost, currently off
        if (auto r = boost_.set_boost(true); !r.ok()) {
            fail("toggle on", r.error());
            return false;
        }
    } else {
        auto r = acquire_ ? acquire_() : Result<ClockBoost>(Err(EINVAL, "no acquire function"));
        if (!r.ok()) {
            fail("acquire", r.error());
            return false;
        }
        boost_ = std::move(r).value();
        if (boost_.path() == BoostPath::StablePstate)
            MAYA_LOG(LogLevel::Info, "boost", "stable_pstate level in use: %s",
                     to_string(boost_.level()));
    }
    (void)throttle_.on_success();
    publish();
    MAYA_LOG(LogLevel::Debug, "boost", "active: boost on (%s) in %llu us", to_string(boost_.path()),
             static_cast<unsigned long long>(last_toggle_us_.load()));
    return true;
}

} // namespace maya
