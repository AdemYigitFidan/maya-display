#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace maya {

// One NTP-style measurement. offset = client clock - host clock (may be negative).
struct SyncSample {
    int64_t offset_us;
    int64_t rtt_us;
    bool operator==(const SyncSample &) const = default;
};

// t0/t3 are host-clock times (PING sent / PONG received); t1/t2 are client-clock times
// (PING received / PONG sent). All differences are taken in int64.
SyncSample ntp_sample(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3);

// Keeps the last 8 accepted samples; the one with the lowest RTT wins (newest on ties).
// Not thread-safe: use from the control thread only.
class ClockSync {
  public:
    static constexpr int kWindow = 8;
    static constexpr int64_t kMaxRttUs = 1'000'000;

    // Rejects rtt < 0 or rtt > 1 s (returns false, state unchanged).
    bool add(SyncSample s);
    bool valid() const { return count_ > 0; }
    int64_t offset_us() const { return best_.offset_us; }
    int64_t best_rtt_us() const { return best_.rtt_us; }
    // host = client - offset. Returns 0 while !valid(); callers must check valid().
    uint64_t client_to_host(uint64_t t_client) const;

  private:
    std::array<SyncSample, kWindow> win_{};
    int head_ = 0;  // next slot to write
    int count_ = 0; // samples held (<= kWindow)
    SyncSample best_{0, 0};
};

// First 8 PINGs 20 ms apart, then one every 2 s.
class PingSchedule {
  public:
    static constexpr uint32_t kBurst = 8;
    static constexpr uint64_t kBurstGapUs = 20'000;
    static constexpr uint64_t kSteadyGapUs = 2'000'000;

    explicit PingSchedule(uint64_t start_us) : next_us_(start_us) {}
    bool due(uint64_t now_us) const { return now_us >= next_us_; }
    void sent(uint64_t now_us);
    uint32_t count() const { return count_; }
    uint64_t next_us() const { return next_us_; }

  private:
    uint64_t next_us_;
    uint32_t count_ = 0;
};

} // namespace maya
