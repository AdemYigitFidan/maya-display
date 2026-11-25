#include "perf_hint.hpp"

#include <android/performance_hint.h>
#include <unistd.h>

#include "log.hpp"

namespace maya::client {

std::unique_ptr<PerfHint> PerfHint::create_for_current_thread(int64_t target_ns) {
    APerformanceHintManager *mgr = APerformanceHint_getManager();
    if (mgr == nullptr) {
        MAYA_LOGW("perf hint: no manager, running without hints");
        return nullptr;
    }
    const int32_t tid = static_cast<int32_t>(gettid());
    APerformanceHintSession *s = APerformanceHint_createSession(mgr, &tid, 1, target_ns);
    if (s == nullptr) {
        MAYA_LOGW("perf hint: createSession failed for tid %d", tid);
        return nullptr;
    }
    return std::unique_ptr<PerfHint>(new PerfHint(s));
}

PerfHint::~PerfHint() {
    if (session_ != nullptr)
        APerformanceHint_closeSession(session_);
}

void PerfHint::report(int64_t actual_ns) noexcept {
    if (session_ != nullptr && actual_ns > 0)
        APerformanceHint_reportActualWorkDuration(session_, actual_ns);
}

} // namespace maya::client
