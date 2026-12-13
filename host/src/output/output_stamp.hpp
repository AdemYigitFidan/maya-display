#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace maya {

// Cross-process memory of the last virtual-output enable/disable. ctest runs every hw test as a
// separate process, so an in-instance timestamp cannot stop back-to-back toggling, which broke
// GNOME Shell on 2026-12-12. Values are CLOCK_BOOTTIME microseconds (monotonic across suspend,
// meaningless after a reboot: a stamp from the future is rejected).
uint64_t boottime_us();

// "$XDG_RUNTIME_DIR/maya-mirror", empty when XDG_RUNTIME_DIR is unset.
std::string default_stamp_dir();

// Creates `dir` (0700) if needed and replaces `dir/name` atomically (temp file + rename).
bool write_stamp(const std::string &dir, const std::string &name, uint64_t value_us);

// nullopt for a missing/garbage file or a value later than `now_us` (stale from before a reboot).
std::optional<uint64_t> read_stamp(const std::string &dir, const std::string &name,
                                   uint64_t now_us);

inline constexpr const char *kStampLastDisable = "output-last-disable";
inline constexpr const char *kStampLastEnable = "output-last-enable"; // CRTC became active
inline constexpr const char *kStampLastTouch = "output-last-touch";   // sysfs `on` written

} // namespace maya
