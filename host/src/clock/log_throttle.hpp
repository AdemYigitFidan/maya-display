#pragma once
#include <cstdint>
#include <optional>

namespace maya {

// Pure rate limiter for repeated failure warnings: the first failure of a
// streak logs, later ones at most once per second. Not thread-safe.
class LogThrottle {
  public:
    enum class Verdict { Log, Suppress };

    Verdict on_failure(uint64_t now_us) {
        if (!in_failure_ || now_us - last_log_us_ >= kIntervalUs) {
            in_failure_ = true;
            last_log_us_ = now_us;
            shown_ = pending_;
            pending_ = 0;
            return Verdict::Log;
        }
        shown_ = ++pending_;
        return Verdict::Suppress;
    }

    // After Log: failures suppressed since the previous line. After Suppress:
    // running count. After a true on_success(): failures suppressed since the
    // last line.
    uint64_t suppressed() const { return shown_; }

    // True exactly once after a failure streak (caller logs the recovery).
    bool on_success() {
        if (!in_failure_)
            return false;
        in_failure_ = false;
        shown_ = pending_;
        pending_ = 0;
        return true;
    }

  private:
    static constexpr uint64_t kIntervalUs = 1'000'000;
    bool in_failure_ = false;
    uint64_t last_log_us_ = 0, pending_ = 0, shown_ = 0;
};

// Periodic count of events that are each logged only at debug level: add() returns the number of
// events since the previous report when a report is due (the first event, then at most one per
// kPeriodUs). Not thread-safe.
class PeriodicCount {
  public:
    static constexpr uint64_t kPeriodUs = 10'000'000;

    std::optional<uint64_t> add(uint64_t now_us) {
        ++count_;
        if (reported_ && now_us - last_us_ < kPeriodUs)
            return std::nullopt;
        reported_ = true;
        last_us_ = now_us;
        const uint64_t n = count_;
        count_ = 0;
        return n;
    }

  private:
    bool reported_ = false;
    uint64_t last_us_ = 0, count_ = 0;
};

} // namespace maya
