#pragma once
#include <time.h>

#include <cstdint>

namespace maya {

inline uint64_t now_ns() noexcept {
    timespec ts;
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

inline uint64_t now_us() noexcept { return now_ns() / 1000u; }

} // namespace maya
