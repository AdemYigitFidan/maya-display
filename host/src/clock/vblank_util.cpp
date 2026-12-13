#include "vblank_util.hpp"

#include <fcntl.h>
#include <poll.h>
#include <xf86drm.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <string>

#include "clock.hpp"

namespace maya {

unsigned vblank_type_flags(uint32_t crtc_index) {
    if (crtc_index == 0)
        return 0;
    if (crtc_index == 1)
        return static_cast<unsigned>(DRM_VBLANK_SECONDARY);
    return (crtc_index << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK;
}

std::optional<uint64_t> vblank_retry_delay_us(int err, uint64_t elapsed_us) {
    if (err == EBUSY && elapsed_us <= 2'000'000)
        return 50'000;
    return std::nullopt;
}

VblankArmDecision decide_waiter_arm(bool pending, uint32_t pending_index, uint32_t crtc_index,
                                    uint64_t armed_us, uint64_t now_us) {
    if (!pending)
        return VblankArmDecision::Arm;
    if (pending_index != crtc_index)
        return VblankArmDecision::Rearm;
    if (now_us >= armed_us && now_us - armed_us >= VblankWatchdog::kTimeoutUs)
        return VblankArmDecision::Rearm;
    return VblankArmDecision::Keep;
}

namespace {
std::atomic<uint64_t> g_waiter_token{1};
struct WaiterEvent {
    uint64_t token = 0;
    bool got = false;
    uint32_t seq = 0;
};
thread_local WaiterEvent *g_waiter_ev = nullptr;

void waiter_vblank_cb(int, unsigned seq, unsigned, unsigned, void *user) {
    if (g_waiter_ev && reinterpret_cast<uintptr_t>(user) == g_waiter_ev->token) {
        g_waiter_ev->got = true;
        g_waiter_ev->seq = seq;
    }
}
} // namespace

Result<VblankWaiter> VblankWaiter::open(const std::string &card_node_path) {
    UniqueFd fd(::open(card_node_path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK));
    if (!fd)
        return Err(errno, "open " + card_node_path + ": " + std::strerror(errno));
    return VblankWaiter(std::move(fd), card_node_path);
}

Result<std::optional<VblankSample>> VblankWaiter::wait(uint32_t crtc_index, int timeout_ms) {
    const auto decision =
        decide_waiter_arm(pending_, pending_index_, crtc_index, armed_us_, now_us());
    if (decision != VblankArmDecision::Keep) {
        if (pending_) { // CRTC changed or request lost: drop it by reopening the private fd
            fd_.reset(::open(path_.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK));
            if (!fd_)
                return Err(errno, "reopen " + path_ + ": " + std::strerror(errno));
            pending_ = false;
        }
        token_ = g_waiter_token.fetch_add(1);
        drmVBlank vbl{};
        vbl.request.type = static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE | DRM_VBLANK_EVENT |
                                                         vblank_type_flags(crtc_index));
        vbl.request.sequence = 1;
        vbl.request.signal = static_cast<unsigned long>(token_);
        if (drmWaitVBlank(fd_.get(), &vbl) != 0)
            return Err(errno, std::string("drmWaitVBlank: ") + std::strerror(errno));
        pending_ = true;
        pending_index_ = crtc_index;
        armed_us_ = now_us();
    }
    pollfd p{fd_.get(), POLLIN, 0};
    int pr = ::poll(&p, 1, timeout_ms);
    if (pr < 0 && errno != EINTR)
        return Err(errno, std::string("poll: ") + std::strerror(errno));
    if (pr <= 0)
        return Ok(std::optional<VblankSample>{});
    WaiterEvent ev;
    ev.token = token_;
    g_waiter_ev = &ev;
    drmEventContext ctx{};
    ctx.version = 2;
    ctx.vblank_handler = &waiter_vblank_cb;
    (void)drmHandleEvent(fd_.get(), &ctx);
    g_waiter_ev = nullptr;
    if (!ev.got)
        return Ok(std::optional<VblankSample>{});
    pending_ = false;
    return Ok(std::optional<VblankSample>{VblankSample{ev.seq, now_us() - armed_us_}});
}

} // namespace maya
