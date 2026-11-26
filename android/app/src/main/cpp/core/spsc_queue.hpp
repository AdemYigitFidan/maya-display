#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace maya::client {

// Wait-free single-producer / single-consumer ring buffer holding exactly N elements.
// Monotonic counters (no wrap ambiguity), N must be a power of two.
template <class T, size_t N> class SpscQueue {
    static_assert(N != 0 && (N & (N - 1)) == 0, "N must be a power of two");

  public:
    bool try_push(const T &v) noexcept {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_.load(std::memory_order_acquire) == N)
            return false;
        buf_[t & (N - 1)] = v;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    bool try_pop(T &out) noexcept {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h == tail_.load(std::memory_order_acquire))
            return false;
        out = buf_[h & (N - 1)];
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

  private:
    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
    alignas(64) T buf_[N]{};
};

} // namespace maya::client
