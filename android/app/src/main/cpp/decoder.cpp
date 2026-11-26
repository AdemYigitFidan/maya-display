#include "decoder.hpp"

#include <cstring>

#include <media/NdkMediaFormat.h>
#include <pthread.h>

#include "log.hpp"
#include "perf_hint.hpp"

namespace maya::client {

namespace {
constexpr int kWorkerWaitMs = 50;
constexpr uint64_t kRebuildRetryUs = 500'000;
} // namespace

Decoder::Decoder(AuPool &pool, AuQueue &queue, Event &au_ready, Stats &stats, DecoderEvents &events)
    : pool_(pool), queue_(queue), au_ready_(au_ready), stats_(stats), events_(events) {}

Decoder::~Decoder() { stop(); }

// ---- NDK callbacks (NDK-internal thread): record + signal only ----

void Decoder::on_input(AMediaCodec *, void *ud, int32_t index) {
    auto *d = static_cast<Decoder *>(ud);
    const uint32_t gen = d->generation_.load(std::memory_order_acquire);
    if (!d->free_in_.try_push(pack_input_index(index, gen)))
        MAYA_LOGE("decoder: free input index queue full, losing index %d (should not happen)",
                  index);
    d->au_ready_.signal();
}

void Decoder::on_output(AMediaCodec *, void *ud, int32_t index, AMediaCodecBufferInfo *info) {
    auto *d = static_cast<Decoder *>(ud);
    // Never call back into the codec from this thread (releaseOutputBuffer blocks forever here).
    OutEntry e;
    // Output indices reuse the input-index packing: {index, generation} with the same staleness rule.
    e.packed_index = pack_input_index(index, d->generation_.load(std::memory_order_acquire));
    e.pts = info->presentationTimeUs;
    e.t_cb_us = now_us();
    e.size = info->size;
    e.flags = info->flags;
    if (!d->out_q_.try_push(e)) {
        // Unreachable in practice (the codec owns ~10 output buffers, the queue holds 64). If it
        // ever happens the buffer can never be released and the codec would stall silently, so
        // force the recovery path instead.
        MAYA_LOGE("decoder: output queue full, losing output buffer %d; forcing recovery", index);
        d->error_pending_.store(true, std::memory_order_release);
    }
    d->au_ready_.signal();
}

void Decoder::drain_outputs() {
    const uint32_t gen = generation_.load(std::memory_order_acquire);
    OutEntry e;
    while (out_q_.try_pop(e)) {
        if (!input_index_current(e.packed_index, gen))
            continue; // buffer of a flushed/destroyed codec state
        // Decide by flags, not size: a codec may report size 0 for surface output.
        const bool render = !(e.flags & (AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG |
                                         AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM));
        if (render) {
            // t_decoded is the NDK callback time (true decode completion); the thread hop to the
            // worker is therefore part of the downstream render_us. Stored BEFORE the release so
            // the renderer can never see t_decoded==0 for a frame that is already on screen.
            auto &tr = stats_.trace[static_cast<uint64_t>(e.pts) & 63];
            tr.t_decoded.store(e.t_cb_us, std::memory_order_release);
            const uint64_t t_recv = tr.t_recv.load(std::memory_order_acquire);
            if (t_recv != 0 && e.t_cb_us >= t_recv)
                stats_.decode_us.add(static_cast<uint32_t>(e.t_cb_us - t_recv));
            stats_.decoded.fetch_add(1, std::memory_order_relaxed);
        }
        const int32_t idx = unpack_input_index(e.packed_index);
        const media_status_t rs =
            AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(idx), render);
        if (rs != AMEDIA_OK)
            MAYA_LOGW("decoder: releaseOutputBuffer(%d) failed: %d", idx, static_cast<int>(rs));
    }
}

// Invalidates every output entry produced so far and empties the queue. Worker-only (it is the
// queue's consumer). Call after the old codec state is gone (flush returned / codec destroyed).
void Decoder::reset_outputs() {
    bump_generation();
    OutEntry discard;
    while (out_q_.try_pop(discard)) {
    }
}

void Decoder::on_format(AMediaCodec *, void *, AMediaFormat *) {}

void Decoder::on_error(AMediaCodec *, void *ud, media_status_t err, int32_t action,
                       const char *detail) {
    auto *d = static_cast<Decoder *>(ud);
    const bool fatal = !AMediaCodecActionCode_isRecoverable(action) &&
                       !AMediaCodecActionCode_isTransient(action);
    MAYA_LOGE("decoder error %d action=%d fatal=%d: %s", static_cast<int>(err), action, fatal,
              detail ? detail : "");
    if (fatal)
        d->error_fatal_.store(true, std::memory_order_release);
    d->error_pending_.store(true, std::memory_order_release);
    d->au_ready_.signal();
}

// ---- codec construction ----

AMediaCodec *Decoder::try_create(const std::string &name, bool use_priority) {
    AMediaCodec *c = AMediaCodec_createCodecByName(name.c_str());
    if (!c) {
        MAYA_LOGW("decoder: createCodecByName(%s) failed", name.c_str());
        return nullptr;
    }
    AMediaCodecOnAsyncNotifyCallback cb{on_input, on_output, on_format, on_error};
    if (AMediaCodec_setAsyncNotifyCallback(c, cb, this) != AMEDIA_OK) {
        AMediaCodec_delete(c);
        return nullptr;
    }
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "video/hevc");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, params_.w);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, params_.h);
    AMediaFormat_setInt32(f, "low-latency", 1);
    AMediaFormat_setInt32(f, "vdec-lowlatency", 1);
    if (use_priority)
        AMediaFormat_setInt32(f, "priority", 0);
    else
        AMediaFormat_setInt32(f, "operating-rate", 32767);
    AMediaFormat_setInt32(f, "max-input-size", 2097152);
    AMediaFormat_setInt32(f, "color-standard", 1); // BT.709
    AMediaFormat_setInt32(f, "color-range", android_color_range(params_.color_range));
    AMediaFormat_setInt32(f, "color-transfer", 3); // SDR
    const media_status_t st = AMediaCodec_configure(c, f, window_, nullptr, 0);
    AMediaFormat_delete(f);
    if (st != AMEDIA_OK) {
        MAYA_LOGW("decoder: configure(%s,%s) rejected: %d", name.c_str(),
                  use_priority ? "priority" : "operating-rate", static_cast<int>(st));
        AMediaCodec_delete(c);
        return nullptr;
    }
    if (AMediaCodec_start(c) != AMEDIA_OK) {
        MAYA_LOGW("decoder: start(%s) failed", name.c_str());
        AMediaCodec_delete(c);
        return nullptr;
    }
    MAYA_LOGI("decoder: %s started %ux%u (%s)", name.c_str(), params_.w, params_.h,
              use_priority ? "priority=0" : "operating-rate");
    return c;
}

AMediaCodec *Decoder::build_codec() {
    const std::string *names[2] = {&params_.name, &params_.fallback_name};
    for (int n = 0; n < 2; ++n) {
        if (names[n]->empty() || (n == 1 && *names[1] == *names[0]))
            continue;
        // operating-rate first; if configure rejects it, retry the same name with priority=0.
        for (int prio = 0; prio < 2; ++prio) {
            if (AMediaCodec *c = try_create(*names[n], prio == 1))
                return c;
        }
    }
    return nullptr;
}

void Decoder::destroy_codec() {
    if (!codec_)
        return;
    // Unregister first so no callback can run against a codec that is being torn down.
    AMediaCodecOnAsyncNotifyCallback none{nullptr, nullptr, nullptr, nullptr};
    AMediaCodec_setAsyncNotifyCallback(codec_, none, nullptr);
    AMediaCodec_stop(codec_);
    AMediaCodec_delete(codec_);
    codec_ = nullptr;
}

// ---- lifecycle ----

bool Decoder::start(const DecoderParams &params, ANativeWindow *out_window,
                    uint32_t initial_idr_reason) {
    if (started_)
        stop();
    params_ = params;
    window_ = out_window;
    policy_.reset_for_start(initial_idr_reason);
    error_pending_.store(false);
    error_fatal_.store(false);
    bump_generation();
    codec_ = build_codec();
    if (!codec_)
        return false;
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { worker_main(); });
    started_ = true;
    return true;
}

void Decoder::stop() {
    if (!started_)
        return;
    running_.store(false, std::memory_order_release);
    au_ready_.signal();
    if (thread_.joinable())
        thread_.join();
    destroy_codec();
    if (held_au_) {
        pool_.release(held_au_);
        held_au_ = nullptr;
    }
    held_ = kNoInputIndex;
    reset_outputs();
    drain_queue();
    started_ = false;
}

// Invalidates every index issued so far. Must run BEFORE flush/start/destroy/build; the queue is
// never cleared afterwards (fresh indices from the new codec state may already be in it).
void Decoder::bump_generation() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    held_ = kNoInputIndex;
}

void Decoder::drain_queue() {
    AuSlot *s = nullptr;
    while (queue_.try_pop(s))
        pool_.release(s);
}

void Decoder::drop_slot(AuSlot *s) {
    stats_.dropped.fetch_add(1, std::memory_order_relaxed);
    pool_.release(s);
}

// ---- worker ----

void Decoder::worker_main() {
    pthread_setname_np(pthread_self(), "decoder-worker");
    uint64_t last_rebuild_try = 0;
    const auto hint = PerfHint::create_for_current_thread();
    while (running_.load(std::memory_order_acquire)) {
        const bool woke = au_ready_.wait_for_ms(kWorkerWaitMs);
        if (!running_.load(std::memory_order_acquire))
            break;
        const uint64_t now = now_us();
        const uint64_t round_start = now;

        if (!codec_) { // earlier recreate failed: retry periodically, discard AUs meanwhile
            AuSlot *s = nullptr;
            while (queue_.try_pop(s))
                drop_slot(s);
            if (now - last_rebuild_try >= kRebuildRetryUs) {
                last_rebuild_try = now;
                reset_outputs();
                codec_ = build_codec();
                if (codec_) {
                    error_pending_.store(false, std::memory_order_release);
                    error_fatal_.store(false, std::memory_order_release);
                    policy_.on_error(now, false);
                    recoveries.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (!codec_)
                continue;
        }

        if (error_pending_.exchange(false, std::memory_order_acq_rel))
            handle_error();

        if (policy_.need_key() && policy_.should_request_idr(now))
            events_.on_decoder_idr_needed(policy_.idr_reason());

        if (codec_) {
            drain_outputs();
            pump_input();
        }
        if (woke) // idle timeouts say nothing about the work duration
            perf_report(hint, static_cast<int64_t>(now_us() - round_start) * 1000);
    }
}

void Decoder::handle_error() {
    errors.fetch_add(1, std::memory_order_relaxed);
    const bool fatal = error_fatal_.exchange(false, std::memory_order_acq_rel);
    const auto action = policy_.on_error(now_us(), fatal);
    bool ok = false;
    if (action == RecoveryPolicy::Action::Flush) {
        // Async mode: start() is required after flush to resume input callbacks.
        bump_generation();
        ok = AMediaCodec_flush(codec_) == AMEDIA_OK;
        // Entries stamped between the first bump and flush() completing belong to the old state.
        reset_outputs();
        ok = ok && AMediaCodec_start(codec_) == AMEDIA_OK;
        if (!ok)
            MAYA_LOGW("decoder: flush/start failed, escalating to recreate");
    }
    if (!ok) {
        MAYA_LOGW("decoder: recreating codec");
        bump_generation();
        destroy_codec(); // unregisters callbacks first
        reset_outputs();
        codec_ = build_codec();
        ok = codec_ != nullptr;
        if (!ok)
            MAYA_LOGE("decoder: recreate failed, will retry");
    }
    if (ok) {
        // Errors raised by the old codec state are obsolete now.
        error_pending_.store(false, std::memory_order_release);
        error_fatal_.store(false, std::memory_order_release);
        recoveries.fetch_add(1, std::memory_order_relaxed);
        if (policy_.should_request_idr(now_us()))
            events_.on_decoder_idr_needed(policy_.idr_reason());
    }
}

void Decoder::pump_input() {
    for (;;) {
        // 1. A free input index of the current generation (stale ones are discarded).
        const uint32_t gen = generation_.load(std::memory_order_acquire);
        if (!input_index_current(held_, gen)) {
            held_ = kNoInputIndex;
            uint64_t p;
            do {
                if (!free_in_.try_pop(p))
                    return;
            } while (!input_index_current(p, gen));
            held_ = p;
        }
        // 2. An AU (held across iterations when its index turned out to be unusable).
        if (!held_au_ && !queue_.try_pop(held_au_)) {
            held_au_ = nullptr;
            return; // keep held_ for the next AU
        }
        AuSlot *s = held_au_;
        // 3. Validate the buffer BEFORE the policy so a bad index never eats a keyframe.
        size_t cap = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(unpack_input_index(held_)), &cap);
        if (!buf) {
            MAYA_LOGW("decoder: input index %d unusable, discarding it", unpack_input_index(held_));
            held_ = kNoInputIndex; // keep the AU for the next index
            continue;
        }
        if (s->size > cap) {
            MAYA_LOGW("decoder: AU %u (%u bytes) exceeds input buffer (%zu)", s->seq, s->size, cap);
            held_au_ = nullptr;
            drop_slot(s);
            continue;
        }
        if (!policy_.allow_au((s->flags & MAYA_FLAG_KEYFRAME) != 0)) {
            held_au_ = nullptr;
            drop_slot(s); // undecodable until the next keyframe
            continue;
        }
        std::memcpy(buf, s->data, s->size);
        auto &tr = stats_.trace[s->seq & 63];
        tr.seq.store(s->seq, std::memory_order_relaxed);
        tr.t_recv.store(s->t_recv_us, std::memory_order_release);
        tr.t_decoded.store(0, std::memory_order_relaxed);
        const media_status_t st = AMediaCodec_queueInputBuffer(
            codec_, static_cast<size_t>(unpack_input_index(held_)), 0, s->size, s->seq, 0);
        held_ = kNoInputIndex;
        held_au_ = nullptr;
        pool_.release(s); // the decoder worker is the only releaser
        if (st != AMEDIA_OK) {
            MAYA_LOGW("decoder: queueInputBuffer failed: %d", static_cast<int>(st));
            policy_.require_key(); // that AU never reached the codec
            error_pending_.store(true, std::memory_order_release);
            return;
        }
    }
}

} // namespace maya::client
