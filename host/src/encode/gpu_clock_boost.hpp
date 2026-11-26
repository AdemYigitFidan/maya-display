#pragma once
#include <functional>
#include <string>
#include <string_view>

#include "drm_device.hpp"
#include "frame_pacer.hpp"
#include "log_throttle.hpp"
#include "result.hpp"

namespace maya {

// How the VCN clock was raised. G5: native encode 9.1 ms at default DPM vs 3.8 ms at vclk 2400 MHz.
enum class BoostPath { None, StablePstate, Sysfs };
enum class BoostPolicy { Auto, StablePstateOnly, SysfsOnly, Off };

const char *to_string(BoostPath p);

// Move-only RAII. The destructor (or release()) undoes the boost.
//  - StablePstate: amdgpu context with AMDGPU_CTX_STABLE_PSTATE_PEAK; the kernel itself restores
//    the previous pstate when the context/fd goes away (also on a crash).
//  - Sysfs: power_dpm_force_performance_level=manual + highest pp_dpm_vclk; undo writes "auto".
class ClockBoost {
  public:
    ClockBoost() = default;
    ClockBoost(ClockBoost &&o) noexcept;
    ClockBoost &operator=(ClockBoost &&o) noexcept;
    ClockBoost(const ClockBoost &) = delete;
    ClockBoost &operator=(const ClockBoost &) = delete;
    ~ClockBoost() { release(); }

    // Auto: StablePstate -> Sysfs -> None (warning, default clocks, not an error).
    static Result<ClockBoost> acquire(const DrmDevice &dev, BoostPolicy policy = BoostPolicy::Auto);
    static Result<ClockBoost> acquire_stable_pstate(const std::string &render_node);
    static Result<ClockBoost> acquire_sysfs(const std::string &device_dir); // <card>/device
    static ClockBoost make_for_test(BoostPath path, std::function<void()> undo);

    BoostPath path() const { return path_; }
    void release(); // idempotent

  private:
    BoostPath path_ = BoostPath::None;
    std::function<void()> undo_;
};

// pp_dpm_vclk table ("0: 800Mhz *"): line index of the highest MHz entry.
Result<int> parse_vclk_table(std::string_view table);

// Pure policy helper: first Ok wins; both failing yields Ok(None) (logs a warning).
Result<ClockBoost> choose_path(const std::function<Result<ClockBoost>()> &stable_pstate,
                               const std::function<Result<ClockBoost>()> &sysfs);

// Acquires the boost when the pacer goes Active and releases it on Idle. Failures are non-fatal.
class ClockBoostGovernor {
  public:
    using Acquire = std::function<Result<ClockBoost>()>;
    explicit ClockBoostGovernor(Acquire acquire);
    ClockBoostGovernor(const DrmDevice &dev, BoostPolicy policy);

    void on_state_change(PacerState s);
    BoostPath active_path() const { return boost_.path(); }
    uint64_t logged_failures() const { return logged_failures_; }

  private:
    Acquire acquire_;
    ClockBoost boost_;
    LogThrottle throttle_;
    uint64_t logged_failures_ = 0;
};

} // namespace maya
