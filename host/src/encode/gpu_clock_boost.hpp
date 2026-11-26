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
//  - StablePstate: amdgpu context with AMDGPU_CTX_STABLE_PSTATE_PEAK. The device + context stay
//    open for the object's lifetime; set_boost(false/true) toggles NONE/PEAK with one ioctl
//    (cheap Idle/Active switching). The kernel itself restores the pstate when the context/fd goes
//    away, so a crash or SIGKILL is safe.
//  - Sysfs (fallback): power_dpm_force_performance_level=manual + highest pp_dpm_vclk; undo
//    writes "auto". LIMITATION: if the process dies abnormally (SIGKILL, segfault) nothing writes
//    "auto" and the GPU stays in manual at the top vclk until someone writes "auto" (or reboot).
//    acquire_sysfs logs a warning when it finds the level already "manual" (stale boost).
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
    // `toggle` (optional) models a keep-open boost: toggle(true/false) switches boost on/off.
    static ClockBoost make_for_test(BoostPath path, std::function<void()> undo,
                                    std::function<Result<void>(bool)> toggle = nullptr);

    BoostPath path() const { return path_; }
    bool toggleable() const { return static_cast<bool>(toggle_); }
    bool boosted() const { return boosted_; }
    // Only for toggleable boosts (StablePstate): ENOTSUP otherwise. Idempotent.
    Result<void> set_boost(bool on);
    void release(); // idempotent; ends the boost completely

  private:
    BoostPath path_ = BoostPath::None;
    std::function<void()> undo_;
    std::function<Result<void>(bool)> toggle_;
    bool boosted_ = false;
};

// pp_dpm_vclk table ("0: 800Mhz *"): line index of the highest MHz entry.
Result<int> parse_vclk_table(std::string_view table);

// Pure policy helper: first Ok wins; both failing yields Ok(None) (logs a warning).
Result<ClockBoost> choose_path(const std::function<Result<ClockBoost>()> &stable_pstate,
                               const std::function<Result<ClockBoost>()> &sysfs);

// Acquires the boost when the pacer goes Active and drops it on Idle. A toggleable boost
// (stable_pstate) is acquired once and kept open: Idle/Active only toggle NONE/PEAK; a sysfs boost
// is released on Idle and re-acquired on Active. Failures are non-fatal.
// Thread contract: used from the FrameLoop capture thread only (construction and destruction
// included); no internal locking.
class ClockBoostGovernor {
  public:
    using Acquire = std::function<Result<ClockBoost>()>;
    explicit ClockBoostGovernor(Acquire acquire);
    ClockBoostGovernor(const DrmDevice &dev, BoostPolicy policy);

    void on_state_change(PacerState s);
    BoostPath active_path() const { return boost_.boosted() ? boost_.path() : BoostPath::None; }
    uint64_t logged_failures() const { return logged_failures_; }
    // Duration (us) of the most recent acquire / toggle / release done by on_state_change.
    uint64_t last_toggle_us() const { return last_toggle_us_; }

  private:
    Acquire acquire_;
    ClockBoost boost_;
    LogThrottle throttle_;
    uint64_t logged_failures_ = 0;
    uint64_t last_toggle_us_ = 0;
};

} // namespace maya
