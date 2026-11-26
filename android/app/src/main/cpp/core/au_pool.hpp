#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "clock.hpp"
#include "event.hpp"
#include "spsc_queue.hpp"

namespace maya::client {

struct AuSlot {
    uint8_t *data;
    uint32_t cap;
    uint32_t size;
    uint32_t seq;
    uint32_t flags;
    uint64_t t_capture_us;
    uint64_t t_recv_us;
};

using AuQueue = SpscQueue<AuSlot *, 4>;

// Fixed pool of AU slots backed by one allocation made in the constructor.
// try_acquire/acquire_wait: single consumer (the network reader).
// release: single producer at a time (decoder worker; the session thread only after joining it).
class AuPool {
  public:
    static constexpr size_t kMaxSlots = 4;

    AuPool(size_t count, size_t slot_bytes)
        : count_(count > kMaxSlots ? kMaxSlots : count),
          slot_bytes_(static_cast<uint32_t>(slot_bytes)),
          mem_(new uint8_t[(count_ ? count_ : 1) * slot_bytes]) {
        slots_.resize(count_);
        for (size_t i = 0; i < count_; ++i) {
            slots_[i] = AuSlot{mem_.get() + i * slot_bytes, static_cast<uint32_t>(slot_bytes),
                               0, 0, 0, 0, 0};
            free_.try_push(&slots_[i]);
        }
    }

    uint32_t slot_bytes() const noexcept { return slot_bytes_; }

    AuSlot *try_acquire() noexcept {
        AuSlot *s = nullptr;
        if (!free_.try_pop(s))
            return nullptr;
        s->size = s->seq = s->flags = 0;
        s->t_capture_us = s->t_recv_us = 0;
        return s;
    }

    AuSlot *acquire_wait(int timeout_ms) noexcept {
        if (AuSlot *s = try_acquire())
            return s;
        const uint64_t deadline = now_us() + static_cast<uint64_t>(timeout_ms > 0 ? timeout_ms : 0) * 1000ull;
        for (;;) {
            const uint64_t now = now_us();
            const int rem_ms = now >= deadline ? 0 : static_cast<int>((deadline - now + 999) / 1000);
            const bool sig = released_.wait_for_ms(rem_ms);
            if (AuSlot *s = try_acquire())
                return s;
            if (!sig && now_us() >= deadline)
                return nullptr;
        }
    }

    void release(AuSlot *s) noexcept {
        free_.try_push(s);
        released_.signal();
    }

  private:
    size_t count_;
    uint32_t slot_bytes_;
    std::unique_ptr<uint8_t[]> mem_;
    std::vector<AuSlot> slots_;
    SpscQueue<AuSlot *, 4> free_;
    Event released_;
};

} // namespace maya::client
