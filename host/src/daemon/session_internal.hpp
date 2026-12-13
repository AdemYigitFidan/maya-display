#pragma once
#include <cstdint>

// Constants shared by session.cpp and session_adb.cpp.
namespace maya::session_detail {

inline constexpr const char *kMod = "session";

inline constexpr uint64_t kSecondChannelTimeoutUs =
    5'000'000;                                         // 2nd channel after the 1st connected
inline constexpr uint64_t kHelloTimeoutUs = 5'000'000; // HELLO after both channels are up
inline constexpr uint64_t kDevicePollUs = 1'000'000;   // adb device polling
inline constexpr uint64_t kReverseCheckUs = 2'000'000; // adb reverse self-heal while waiting
inline constexpr int kSliceMs = 200;                   // max time one loop step blocks
// enable() -> first vblank on the forced-on DP output's CRTC. Measured (docs/olcumler/ekler/s08):
// the CRTC starts delivering vblanks only ~3.2-3.4 s after enable(), so 3 s is too tight.
inline constexpr uint64_t kVblankSettleTimeoutUs = 10'000'000;
inline constexpr uint64_t kVblankSettleNoticeUs = 1'000'000; // log "waiting ..." once after this
inline constexpr uint64_t kHealthPeriodUs = 10'000'000;      // "health fds= rss_kib=" log period

// Largest mode the tablet panel can show; sizes the socket/sender buffers before the real mode
// is known.
inline constexpr uint32_t kRefW = 2944, kRefH = 1840;

} // namespace maya::session_detail
