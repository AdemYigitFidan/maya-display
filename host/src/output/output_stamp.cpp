#include "output_stamp.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "log.hpp"

namespace maya {

namespace {
constexpr const char *kLog = "output_stamp";
}

uint64_t boottime_us() {
    timespec ts;
    ::clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1'000'000ull +
           static_cast<uint64_t>(ts.tv_nsec) / 1000u;
}

std::string default_stamp_dir() {
    const char *x = std::getenv("XDG_RUNTIME_DIR");
    if (!x || !*x)
        return "";
    return std::string(x) + "/maya-mirror";
}

bool write_stamp(const std::string &dir, const std::string &name, uint64_t value_us) {
    if (dir.empty())
        return false;
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        MAYA_LOG(LogLevel::Debug, kLog, "mkdir %s: %s", dir.c_str(), std::strerror(errno));
        return false;
    }
    const std::string tmp = dir + "/." + name + ".tmp" + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    const std::string text = std::to_string(value_us) + "\n";
    bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), (dir + "/" + name).c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::optional<uint64_t> read_stamp(const std::string &dir, const std::string &name,
                                   uint64_t now_us) {
    if (dir.empty())
        return std::nullopt;
    const std::string path = dir + "/" + name;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        MAYA_LOG(LogLevel::Debug, kLog, "no stamp %s", path.c_str());
        return std::nullopt;
    }
    char buf[64];
    ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) {
        MAYA_LOG(LogLevel::Debug, kLog, "empty stamp %s", path.c_str());
        return std::nullopt;
    }
    buf[n] = 0;
    char *end = nullptr;
    errno = 0;
    unsigned long long v = std::strtoull(buf, &end, 10);
    if (errno != 0 || end == buf || (*end != '\n' && *end != 0) || buf[0] == '-') {
        MAYA_LOG(LogLevel::Debug, kLog, "garbage stamp %s", path.c_str());
        return std::nullopt;
    }
    if (v > now_us) {
        MAYA_LOG(LogLevel::Debug, kLog, "stamp %s is from the future (reboot?), ignoring",
                 path.c_str());
        return std::nullopt;
    }
    return static_cast<uint64_t>(v);
}

} // namespace maya
