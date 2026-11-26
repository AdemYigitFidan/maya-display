#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include <media/NdkMediaCodec.h>

#include "core/au_pool.hpp"
#include "core/decoder_policy.hpp"
#include "core/event.hpp"
#include "core/input_index.hpp"
#include "core/spsc_queue.hpp"
#include "core/stats.hpp"

struct ANativeWindow;

namespace maya::client {

struct DecoderParams {
    std::string name, fallback_name;
    uint16_t w = 0, h = 0;
    uint8_t color_range = 1; // protocol value (0 limited, 1 full)
};

struct DecoderEvents {
    virtual ~DecoderEvents() = default;
    virtual void on_decoder_idr_needed(uint32_t reason) = 0;
};

// Async HEVC decoder (AMediaCodec). NDK callbacks only record state and signal; all codec calls
// (including releaseOutputBuffer: calling it from the callback thread deadlocks the codec on the
// target device) and AuSlot releases happen on the "decoder-worker" thread.
class Decoder {
  public:
    Decoder(AuPool &pool, AuQueue &queue, Event &au_ready, Stats &stats, DecoderEvents &events);
    ~Decoder();
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;

    // initial_idr_reason (MAYA_IDR_REASON_*): reason of the first REQUEST_IDR, sent by the worker.
    bool start(const DecoderParams &params, ANativeWindow *out_window, uint32_t initial_idr_reason);
    void stop(); // idempotent; joins the worker, then releases any queued slots
    // Releases every queued slot. Call only while the worker is not running (after stop()).
    void drain_queue();

    std::atomic<uint32_t> errors{0}, recoveries{0};

    // Self-test only: behaves exactly like the async error callback (flush path, or recreate when
    // fatal). Reachable solely through the NativeBridge.selfTestInjectError JNI hook.
    void inject_error_for_test(bool fatal) {
        if (fatal)
            error_fatal_.store(true, std::memory_order_release);
        error_pending_.store(true, std::memory_order_release);
        au_ready_.signal();
    }

  private:
    static void on_input(AMediaCodec *, void *ud, int32_t index);
    static void on_output(AMediaCodec *, void *ud, int32_t index, AMediaCodecBufferInfo *info);
    static void on_format(AMediaCodec *, void *ud, AMediaFormat *fmt);
    static void on_error(AMediaCodec *, void *ud, media_status_t err, int32_t action,
                         const char *detail);

    AMediaCodec *build_codec();
    AMediaCodec *try_create(const std::string &name, bool use_priority);
    void destroy_codec();
    void worker_main();
    void handle_error();
    void pump_input();
    void drain_outputs();
    void reset_outputs();
    void bump_generation();
    void drop_slot(AuSlot *s);

    AuPool &pool_;
    AuQueue &queue_;
    Event &au_ready_;
    Stats &stats_;
    DecoderEvents &events_;

    DecoderParams params_;
    ANativeWindow *window_ = nullptr;
    AMediaCodec *codec_ = nullptr; // worker-owned while running
    RecoveryPolicy policy_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    bool started_ = false;

    // Decoded-output notification handed from the NDK thread to the worker, which releases it.
    struct OutEntry {
        uint64_t packed_index = kNoInputIndex; // {index, generation}
        int64_t pts = 0;
        uint64_t t_cb_us = 0;
        int32_t size = 0;
        uint32_t flags = 0;
    };
    SpscQueue<OutEntry, 64> out_q_; // producer: NDK thread, consumer: worker
    SpscQueue<uint64_t, 32> free_in_; // packed {index,generation}; producer: NDK thread, consumer: worker
    uint64_t held_ = kNoInputIndex;    // worker-only: free input index waiting for an AU
    AuSlot *held_au_ = nullptr;        // worker-only: popped AU waiting for a usable index
    std::atomic<uint32_t> generation_{0};
    std::atomic<bool> error_pending_{false};
    std::atomic<bool> error_fatal_{false};
};

} // namespace maya::client
