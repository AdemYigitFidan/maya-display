#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace maya::client {

// Sliding window over the last 64 samples with nearest-rank percentiles (ceil(p*n)-1).
// One writer thread calls add(); any other thread may call p50()/p95(). Lock-free, no allocation
// on the writer path. Readers may observe a sample that is being overwritten (benign).
class LatencyWindow {
  public:
    static constexpr uint32_t kSize = 64;

    void add(uint32_t us) noexcept {
        uint32_t n = count_.load(std::memory_order_relaxed);
        buf_[n & (kSize - 1)].store(us, std::memory_order_relaxed);
        count_.store(n + 1, std::memory_order_release);
    }

    uint32_t p50() const noexcept { return percentile(50); }
    uint32_t p95() const noexcept { return percentile(95); }

  private:
    uint32_t percentile(uint32_t p) const noexcept {
        uint32_t total = count_.load(std::memory_order_acquire);
        uint32_t n = total < kSize ? total : kSize;
        if (n == 0)
            return 0;
        std::array<uint32_t, kSize> tmp;
        for (uint32_t i = 0; i < n; ++i)
            tmp[i] = buf_[i].load(std::memory_order_relaxed);
        std::sort(tmp.begin(), tmp.begin() + n);
        uint32_t rank = (p * n + 99) / 100; // ceil(p*n/100)
        if (rank == 0)
            rank = 1;
        return tmp[rank - 1];
    }

    std::array<std::atomic<uint32_t>, kSize> buf_{};
    std::atomic<uint32_t> count_{0};
};

} // namespace maya::client
