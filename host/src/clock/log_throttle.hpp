#pragma once
#include <cstdint>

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

} // namespace maya
