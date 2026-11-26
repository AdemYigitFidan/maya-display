#pragma once

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "clock.hpp"

namespace maya::client {

// Auto-reset binary event (futex based). Any number of signalers, ONE waiter.
// A signal that arrives before wait is remembered (wait returns true immediately).
class Event {
  public:
    void signal() noexcept {
        if (state_.exchange(1, std::memory_order_release) == 0)
            futex(FUTEX_WAKE_PRIVATE, 1, nullptr);
    }

    // Returns true if signaled (and consumes the signal), false on timeout.
    bool wait_for_ms(int ms) noexcept {
        if (consume())
            return true;
        if (ms <= 0)
            return false;
        const uint64_t deadline = now_us() + static_cast<uint64_t>(ms) * 1000ull;
        for (;;) {
            const uint64_t now = now_us();
            if (now >= deadline)
                return consume();
            const uint64_t rem = deadline - now;
            timespec ts;
            ts.tv_sec = static_cast<time_t>(rem / 1000000ull);
            ts.tv_nsec = static_cast<long>((rem % 1000000ull) * 1000ull);
            futex(FUTEX_WAIT_PRIVATE, 0, &ts); // returns immediately if state_ != 0
            if (consume())
                return true;
        }
    }

  private:
    bool consume() noexcept { return state_.exchange(0, std::memory_order_acquire) == 1; }

    void futex(int op, uint32_t val, const timespec *ts) noexcept {
        syscall(SYS_futex, reinterpret_cast<uint32_t *>(&state_), op, val, ts, nullptr, 0);
    }

    std::atomic<uint32_t> state_{0};
};

} // namespace maya::client
