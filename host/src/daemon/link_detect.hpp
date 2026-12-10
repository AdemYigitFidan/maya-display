#pragma once
#include <optional>
#include <string>
#include <vector>

#include "adb_client.hpp"
#include "rate_controller.hpp"

namespace maya {

struct LinkInfo {
    LinkClass link;
    int speed_mbps;
    bool known;
};

// Reads the USB link speed from sysfs. 1) <dir>/<dev.usb>/speed; 2) if dev.usb is empty (or has
// no speed), the first direct child whose `serial` equals dev.serial; 3) {Usb2, 0, false}.
// The scan is one directory level deep.
LinkInfo detect_link(const std::string &sysfs_usb_dir, const AdbDevice &dev);

// First device whose state is "device". Otherwise nullopt, with a human-readable hint
// (unauthorized / offline / no device) written to *hint when it is non-null.
std::optional<AdbDevice> select_device(const std::vector<AdbDevice> &devices, std::string *hint);

} // namespace maya
