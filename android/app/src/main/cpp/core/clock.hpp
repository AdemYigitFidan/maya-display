#pragma once

#include <cstdint>
#include <ctime>

namespace maya::client {

// Monotonic microseconds (CLOCK_MONOTONIC).
inline uint64_t now_us() noexcept {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000ull + static_cast<uint64_t>(ts.tv_nsec) / 1000ull;
}

} // namespace maya::client
