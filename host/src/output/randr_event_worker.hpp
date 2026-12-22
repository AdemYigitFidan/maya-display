#pragma once
#include <xcb/xcb.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "virtual_output.hpp"

namespace maya {

// Moves RandR event handling (X round trips in VirtualOutput::refresh_mode) off the
// capture thread. Coalescing: any number of relevant posts while a refresh is running
// or pending collapse into ONE further refresh.
//
// Threading:
//  - post() is called from the capture thread: O(1), no X calls (only the pure-parse
//    VirtualOutput::event_relevant, which returns the output name by value: no heap allocation
//    for names within std::string's small buffer, 15 characters with libstdc++). Irrelevant
//    events do not wake the worker.
//  - refresh_mode() and therefore VirtualOutput's mode-change callback run on the
//    worker thread: consumers (S07 EncodePipeline / FrameLoop requests) must be
//    thread-safe. FrameLoop::request_idr/set_sender_busy are (eventfd-based).
//
// Lifetime: the worker references `out`; it MUST be destroyed BEFORE the VirtualOutput
// (declare it after the VirtualOutput so reverse destruction order does it). The
// destructor drains/ignores pending work, waits for an in-flight refresh and joins. Nothing may
// call post() once destruction has started: stop the capture thread first.
class RandrEventWorker {
  public:
    explicit RandrEventWorker(VirtualOutput &out);
    ~RandrEventWorker();
    RandrEventWorker(const RandrEventWorker &) = delete;
    RandrEventWorker &operator=(const RandrEventWorker &) = delete;

    void post(const xcb_generic_event_t &ev);

  private:
    void run();

    VirtualOutput &out_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool pending_ = false; // guarded by mu_
    bool stop_ = false;    // guarded by mu_
    std::thread thread_;
};

} // namespace maya
