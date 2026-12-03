#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "drm_device.hpp"
#include "frame_pacer.hpp"
#include "log_throttle.hpp"
#include "result.hpp"

namespace maya {

// How the VCN clock was raised. G5: native encode 9.1 ms at default DPM vs 3.8 ms at vclk 2400 MHz.
enum class BoostPath { None, StablePstate, Sysfs };
enum class BoostPolicy { Auto, StablePstateOnly, SysfsOnly, Off };

// amdgpu stable pstate level used for the boost (K-08, S07 measurement): MIN_SCLK and STANDARD give
// the same VCN speed as PEAK at ~19-21 W; PEAK costs 35-40 W and can slow the CPU (shared APU power
// budget), so it is only used when explicitly requested (spikes/measurements).
enum class PstateLevel { MinSclk, Standard, Peak };

const char *to_string(BoostPath p);
const char *to_string(PstateLevel l);

// Tries `requested` with `try_level`; MinSclk falls back to Standard when rejected. Standard and
// Peak never fall back. Returns the level that was applied.
Result<PstateLevel> choose_pstate_level(PstateLevel requested,
                                        const std::function<Result<void>(PstateLevel)> &try_level);

// Move-only RAII. The destructor (or release()) undoes the boost.
//  - StablePstate: amdgpu context with a stable pstate (default MIN_SCLK, fallback STANDARD, PEAK
//    only on explicit request). The device + context stay open for the object's lifetime;
//    set_boost(false/true) toggles NONE/<level> with one ioctl (11-16 ms when the level changes)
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
    static Result<ClockBoost> acquire(const DrmDevice &dev, BoostPolicy policy = BoostPolicy::Auto,
                                      PstateLevel level = PstateLevel::MinSclk);
    static Result<ClockBoost> acquire_stable_pstate(const std::string &render_node,
                                                    PstateLevel level = PstateLevel::MinSclk);
    static Result<ClockBoost> acquire_sysfs(const std::string &device_dir); // <card>/device
    // `toggle` (optional) models a keep-open boost: toggle(true/false) switches boost on/off.
    static ClockBoost make_for_test(BoostPath path, std::function<void()> undo,
                                    std::function<Result<void>(bool)> toggle = nullptr,
                                    PstateLevel level = PstateLevel::MinSclk);

    BoostPath path() const { return path_; }
    PstateLevel level() const { return level_; } // meaningful for StablePstate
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
    PstateLevel level_ = PstateLevel::MinSclk;
};

// pp_dpm_vclk table ("0: 800Mhz *"): line index of the highest MHz entry.
Result<int> parse_vclk_table(std::string_view table);

// Pure policy helper: first Ok wins; both failing yields Ok(None) (logs a warning).
Result<ClockBoost> choose_path(const std::function<Result<ClockBoost>()> &stable_pstate,
                               const std::function<Result<ClockBoost>()> &sysfs);

// Pure release-hysteresis state machine (no threads, no clock of its own): boost-on is wanted
// immediately on Active; after Idle it is released only once Idle has lasted `hold_us`
// continuously (Active in between cancels). Starts in the released state.
class ReleaseHysteresis {
  public:
    explicit ReleaseHysteresis(uint64_t hold_us) : hold_us_(hold_us) {}
    // Returns true if the wanted state may change (Active seen, or Idle started a hold).
    bool on_state(PacerState s, uint64_t now_us);
    bool want_boost(uint64_t now_us); // evaluates the hold expiry
    // Time until the pending release fires (0 = due now); nullopt if none is pending.
    std::optional<uint64_t> time_to_release(uint64_t now_us) const;

  private:
    uint64_t hold_us_;
    bool want_ = false;
    bool idle_ = false;
    uint64_t idle_since_ = 0;
};

// Applies VCN clock boost for the pacer state. All ioctl/sysfs work (acquire, toggle, release,
// each 10+ ms) runs on a helper thread owned by the governor (nice +5, never a real-time policy);
// on_state_change only records the wanted state (latest wins) and wakes the helper, so the capture
// thread never waits on a syscall. Release is delayed by `release_hold_us` of continuous Idle
// (default 2 s); Active boosts immediately. A toggleable boost (stable_pstate) is acquired once and
// kept open (NONE/<level> toggles); a sysfs boost is released/re-acquired. Failures are non-fatal.
// Destruction stops the helper and closes the context (the kernel restores the pstate).
// Thread contract: on_state_change from one thread (the capture thread); the getters are safe from
// any thread.
class ClockBoostGovernor {
  public:
    using Acquire = std::function<Result<ClockBoost>()>;
    struct Options {
        uint64_t release_hold_us = 2'000'000;
        std::function<uint64_t()> clock = nullptr; // injectable (tests); default now_us()
    };
    explicit ClockBoostGovernor(Acquire acquire)
        : ClockBoostGovernor(std::move(acquire), Options{}) {}
    ClockBoostGovernor(Acquire acquire, Options opt);
    ClockBoostGovernor(const DrmDevice &dev, BoostPolicy policy,
                       PstateLevel level = PstateLevel::MinSclk);
    ~ClockBoostGovernor();
    ClockBoostGovernor(const ClockBoostGovernor &) = delete;
    ClockBoostGovernor &operator=(const ClockBoostGovernor &) = delete;

    void on_state_change(PacerState s); // O(1): mutex + futex wake, no ioctl
    BoostPath active_path() const { return active_path_.load(std::memory_order_relaxed); }
    // Level of the held stable pstate (meaningful when active_path() == StablePstate).
    PstateLevel active_level() const { return level_.load(std::memory_order_relaxed); }
    uint64_t logged_failures() const { return logged_failures_.load(std::memory_order_relaxed); }
    // Duration (us) of the most recent acquire / toggle / release, measured on the helper thread.
    uint64_t last_toggle_us() const { return last_toggle_us_.load(std::memory_order_relaxed); }

  private:
    void run();
    bool apply(bool want); // true on success

    Acquire acquire_;
    std::function<uint64_t()> clock_;
    // helper-thread only
    ClockBoost boost_;
    LogThrottle throttle_;
    // shared
    std::mutex m_;
    std::condition_variable cv_;
    ReleaseHysteresis hyst_;
    bool applied_want_ = false;
    bool failed_ = false;
    bool stop_ = false;
    std::atomic<BoostPath> active_path_{BoostPath::None};
    std::atomic<PstateLevel> level_{PstateLevel::MinSclk};
    std::atomic<uint64_t> logged_failures_{0};
    std::atomic<uint64_t> last_toggle_us_{0};
    std::thread thread_; // last: started after all other members are constructed
};

} // namespace maya
