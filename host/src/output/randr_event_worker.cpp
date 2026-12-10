#include "randr_event_worker.hpp"

namespace maya {

RandrEventWorker::RandrEventWorker(VirtualOutput &out) : out_(out) {
    thread_ = std::thread([this] { run(); });
}

RandrEventWorker::~RandrEventWorker() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_one();
    thread_.join();
}

void RandrEventWorker::post(const xcb_generic_event_t &ev) {
    if (!out_.event_relevant(ev))
        return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        pending_ = true;
    }
    cv_.notify_one();
}

void RandrEventWorker::run() {
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
        cv_.wait(lk, [this] { return pending_ || stop_; });
        if (stop_)
            return;
        pending_ = false;
        lk.unlock();
        out_.refresh_mode();
        lk.lock();
    }
}

} // namespace maya
