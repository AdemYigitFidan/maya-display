#include "link_detect.hpp"

#include <dirent.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace maya {
namespace {

std::optional<std::string> read_first_line(const std::string &path) {
    std::ifstream f(path);
    if (!f)
        return std::nullopt;
    std::string line;
    std::getline(f, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
        line.pop_back();
    return line;
}

std::optional<int> read_speed(const std::string &dir) {
    auto s = read_first_line(dir + "/speed");
    if (!s || s->empty())
        return std::nullopt;
    char *end = nullptr;
    long v = std::strtol(s->c_str(), &end, 10);
    if (end == s->c_str() || v <= 0 || v > 1'000'000)
        return std::nullopt;
    return static_cast<int>(v);
}

LinkInfo make_info(int mbps) { return {link_class_from_speed(mbps), mbps, true}; }

bool safe_component(const std::string &s) {
    return !s.empty() && s.find('/') == std::string::npos && s != "." && s != ".." &&
           s.find("..") == std::string::npos;
}

} // namespace

LinkInfo detect_link(const std::string &sysfs_usb_dir, const AdbDevice &dev) {
    if (safe_component(dev.usb)) {
        if (auto v = read_speed(sysfs_usb_dir + "/" + dev.usb))
            return make_info(*v);
    }
    if (!dev.serial.empty()) {
        if (DIR *d = ::opendir(sysfs_usb_dir.c_str())) {
            struct Closer {
                DIR *d;
                ~Closer() { ::closedir(d); }
            } closer{d};
            while (const dirent *e = ::readdir(d)) {
                std::string name = e->d_name;
                if (!safe_component(name))
                    continue;
                std::string sub = sysfs_usb_dir + "/" + name;
                auto ser = read_first_line(sub + "/serial");
                if (ser && *ser == dev.serial) {
                    if (auto v = read_speed(sub))
                        return make_info(*v);
                }
            }
        }
    }
    return {LinkClass::Usb2, 0, false};
}

std::optional<AdbDevice> select_device(const std::vector<AdbDevice> &devices, std::string *hint) {
    bool unauthorized = false, offline = false;
    for (const AdbDevice &d : devices) {
        if (d.state == "device")
            return d;
        if (d.state == "unauthorized")
            unauthorized = true;
        else if (d.state == "offline")
            offline = true;
    }
    if (hint) {
        if (unauthorized)
            *hint = "device is unauthorized: Allow USB debugging on the tablet";
        else if (offline)
            *hint = "device is offline: replug the USB cable or restart adb";
        else
            *hint = "no device connected";
    }
    return std::nullopt;
}

} // namespace maya
