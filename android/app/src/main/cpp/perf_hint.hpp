#pragma once

#include <cstdint>
#include <memory>

struct APerformanceHintSession;

namespace maya::client {

// Thin wrapper over APerformanceHint (API 33+; minSdk is 34). A session is bound to the thread that
// creates it. A null manager or session degrades to a no-op.
class PerfHint {
  public:
    // Returns nullptr when the platform provides no hint manager/session.
    static std::unique_ptr<PerfHint> create_for_current_thread(int64_t target_ns = 16'666'667);
    ~PerfHint();
    PerfHint(const PerfHint &) = delete;
    PerfHint &operator=(const PerfHint &) = delete;

    void report(int64_t actual_ns) noexcept;

  private:
    explicit PerfHint(APerformanceHintSession *s) : session_(s) {}
    APerformanceHintSession *session_;
};

// Null-safe helper for call sites holding a possibly-null unique_ptr.
inline void perf_report(const std::unique_ptr<PerfHint> &h, int64_t actual_ns) noexcept {
    if (h)
        h->report(actual_ns);
}

} // namespace maya::client
