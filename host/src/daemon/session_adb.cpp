#include <algorithm>
#include <string>

#include "clock.hpp"
#include "link_detect.hpp"
#include "log.hpp"
#include "session.hpp"
#include "session_internal.hpp"

// adb-side states of the Session: device wait, adb reverse and its self-heal.
namespace maya {

using namespace session_detail;

// ---------------------------------------------------------------------------------- WaitDevice

void Session::poll_device() {
    if (!adb_server_ok_) {
        auto r = adb_->ensure_server();
        if (!r.ok()) {
            if (last_hint_ != r.error().message) {
                MAYA_LOG(LogLevel::Warn, kMod, "adb server: %s", r.error().message.c_str());
                last_hint_ = r.error().message;
            }
            return;
        }
        adb_server_ok_ = true;
    }
    auto devs = adb_->devices();
    if (!devs.ok()) {
        adb_server_ok_ = false;
        if (last_hint_ != devs.error().message) {
            MAYA_LOG(LogLevel::Warn, kMod, "adb devices: %s", devs.error().message.c_str());
            last_hint_ = devs.error().message;
        }
        return;
    }
    std::string hint;
    auto sel = select_device(devs.value(), &hint);
    if (!sel) {
        if (hint != last_hint_) { // log only when the hint changes
            MAYA_LOG(LogLevel::Info, kMod, "waiting for tablet: %s", hint.c_str());
            last_hint_ = hint;
        }
        return;
    }
    last_hint_.clear();
    device_ = *sel;
    const LinkInfo li = detect_link(opts_.sysfs_usb_dir, device_);
    link_ = opts_.link_override.value_or(li.link);
    MAYA_LOG(LogLevel::Info, kMod, "tablet %s (%s) found; link %s (%d Mbps%s)",
             device_.serial.c_str(), device_.model.c_str(),
             link_ == LinkClass::Usb3 ? "usb3" : "usb2", li.speed_mbps,
             opts_.link_override ? ", overridden" : (li.known ? "" : ", unknown"));
    if (link_ == LinkClass::Usb2)
        MAYA_LOG(LogLevel::Info, kMod,
                 "tablet is on a USB 2.0 link: using the USB 2 bitrate profile (a USB 3 cable and "
                 "port select the higher one)");
    server_->set_video_sndbuf(video_sndbuf_bytes(make_rc_config(kRefW, kRefH, link_)));
    fsm_.on(SEvent::DeviceReady);
}

void Session::step_wait_device() {
    const uint64_t now = now_us();
    if (now >= next_device_poll_us_) {
        poll_device();
        next_device_poll_us_ = now_us() + kDevicePollUs;
        if (fsm_.state() != SState::WaitDevice)
            return;
    }
    const uint64_t wait_us = next_device_poll_us_ > now_us() ? next_device_poll_us_ - now_us() : 0;
    pump(static_cast<int>(std::min<uint64_t>(kSliceMs, wait_us / 1000 + 1)));
}

// -------------------------------------------------------------------------------------- Reverse

void Session::step_reverse() {
    const std::string &s = device_.serial;
    const std::string vport = std::to_string(opts_.cfg.video_port),
                      cport = std::to_string(opts_.cfg.control_port);
    auto r = adb_->reverse_add(s, "tcp:" + vport, "tcp:" + std::to_string(port(Channel::Video)));
    if (r.ok())
        r = adb_->reverse_add(s, "tcp:" + cport, "tcp:" + std::to_string(port(Channel::Control)));
    if (!r.ok()) {
        MAYA_LOG(LogLevel::Warn, kMod, "adb reverse failed: %s", r.error().message.c_str());
        (void)adb_->reverse_remove_all(s);
        next_device_poll_us_ = now_us() + kDevicePollUs;
        fsm_.on(SEvent::ReverseFailed);
        return;
    }
    reversed_ = true;
    auto l = adb_->reverse_list(s);
    MAYA_LOG(LogLevel::Info, kMod, "adb reverse active: %s",
             l.ok() ? l.value().c_str() : l.error().message.c_str());
    next_reverse_check_us_ = now_us() + kReverseCheckUs;
    fsm_.on(SEvent::ReverseOk);
}

// The reverse mapping is per device connection: after a replug it is gone. While idle, verify
// it now and then and re-add it, so the tablet app can connect again without a daemon restart.
void Session::maintain_reverse() {
    if (!adb_ || !reversed_ || now_us() < next_reverse_check_us_)
        return;
    next_reverse_check_us_ = now_us() + kReverseCheckUs;
    const std::string v = "tcp:" + std::to_string(opts_.cfg.video_port),
                      c = "tcp:" + std::to_string(opts_.cfg.control_port);
    auto l = adb_->reverse_list(device_.serial);
    if (l.ok() && l.value().find(v) != std::string::npos && l.value().find(c) != std::string::npos)
        return;
    MAYA_LOG(LogLevel::Info, kMod, "adb reverse missing (device replugged?); re-adding");
    auto r = adb_->reverse_add(device_.serial, v, "tcp:" + std::to_string(port(Channel::Video)));
    if (r.ok())
        r = adb_->reverse_add(device_.serial, c, "tcp:" + std::to_string(port(Channel::Control)));
    if (!r.ok() && last_hint_ != r.error().message) {
        MAYA_LOG(LogLevel::Warn, kMod, "adb reverse re-add failed: %s", r.error().message.c_str());
        last_hint_ = r.error().message;
    }
}

} // namespace maya
