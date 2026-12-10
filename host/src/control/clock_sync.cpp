#include "clock_sync.hpp"

#include <cstddef>

namespace maya {

SyncSample ntp_sample(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3) {
    // Differences within one clock are small; cast each operand first so a cross-clock
    // difference is never formed in unsigned arithmetic.
    const int64_t s0 = static_cast<int64_t>(t0), s1 = static_cast<int64_t>(t1);
    const int64_t s2 = static_cast<int64_t>(t2), s3 = static_cast<int64_t>(t3);
    SyncSample r;
    r.rtt_us = (s3 - s0) - (s2 - s1);
    r.offset_us = ((s1 - s0) + (s2 - s3)) / 2;
    return r;
}

bool ClockSync::add(SyncSample s) {
    if (s.rtt_us < 0 || s.rtt_us > kMaxRttUs)
        return false;
    win_[static_cast<size_t>(head_)] = s;
    head_ = (head_ + 1) % kWindow;
    if (count_ < kWindow)
        ++count_;
    // Recompute the minimum; iterate oldest -> newest so a newer sample wins ties.
    const int oldest = (head_ - count_ + kWindow) % kWindow;
    best_ = win_[static_cast<size_t>(oldest)];
    for (int i = 1; i < count_; ++i) {
        const SyncSample &c = win_[static_cast<size_t>((oldest + i) % kWindow)];
        if (c.rtt_us <= best_.rtt_us)
            best_ = c;
    }
    return true;
}

uint64_t ClockSync::client_to_host(uint64_t t_client) const {
    if (!valid())
        return 0;
    return static_cast<uint64_t>(static_cast<int64_t>(t_client) - best_.offset_us);
}

void PingSchedule::sent(uint64_t now_us) {
    ++count_;
    next_us_ = now_us + (count_ < kBurst ? kBurstGapUs : kSteadyGapUs);
}

} // namespace maya
