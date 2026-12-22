#include "stats_csv.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cstring>

namespace maya {

namespace {
// Clock-offset error allowed before a sample "received before its frame was captured" is taken to
// belong to an earlier connection (seconds older than this after any reconnect).
constexpr uint64_t kStaleSlackUs = 1'000'000;
} // namespace

void FrameMetaRing::put(const FrameMeta &m) {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t i = m.seq % kSlots;
    slots_[i] = m;
    used_[i] = 1;
}

std::optional<FrameMeta> FrameMetaRing::get(uint32_t seq) const {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t i = seq % kSlots;
    if (used_[i] && slots_[i].seq == seq)
        return slots_[i];
    return std::nullopt;
}

std::string csv_header() {
    return "seq,t_capture_us,t_recv_us,t_decoded_us,t_swap_us,latency_us,bytes,qp,kind";
}

std::string format_csv_row(const CsvRow &r) {
    char buf[256];
    int n = std::snprintf(buf, sizeof buf,
                          "%" PRIu32 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRId64
                          ",%" PRIu32 ",%u,%c",
                          r.seq, r.t_capture, r.t_recv, r.t_decoded, r.t_swap, r.latency_us,
                          r.bytes, static_cast<unsigned>(r.qp), r.kind);
    if (n < 0)
        return {};
    return std::string(buf,
                       static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof buf) - 1)));
}

std::vector<CsvRow> rows_from_stats(const MayaStats &st, const ClockSync &clock,
                                    const FrameMetaRing &meta, uint32_t &last_seq,
                                    uint64_t &unmatched) {
    std::vector<CsvRow> out;
    if (!clock.valid())
        return out;
    const uint32_t n = std::min<uint32_t>(st.n_samples, MAYA_MAX_FRAME_SAMPLES);
    for (uint32_t i = 0; i < n; ++i) {
        const MayaFrameSample &s = st.samples[i];
        if (static_cast<int32_t>(s.seq - last_seq) <= 0)
            continue; // already seen (windows overlap)
        // The tablet's sample ring outlives a connection, so the first STATS after a reconnect
        // can carry old, high seq values: only a sample that matches a frame of THIS connection
        // may advance last_seq.
        auto m = meta.get(s.seq);
        if (!m) {
            if (s.t_swap_us != 0)
                ++unmatched;
            continue;
        }
        if (clock.client_to_host(s.t_recv_us) + kStaleSlackUs < m->t_capture_us)
            continue; // same seq as a live frame, but received long before that was captured
        last_seq = s.seq;
        if (s.t_swap_us == 0)
            continue; // not shown yet
        CsvRow r{};
        r.seq = s.seq;
        r.t_capture = m->t_capture_us;
        r.t_recv = clock.client_to_host(s.t_recv_us);
        r.t_decoded = clock.client_to_host(s.t_decoded_us);
        r.t_swap = clock.client_to_host(s.t_swap_us);
        r.latency_us = static_cast<int64_t>(r.t_swap) - static_cast<int64_t>(r.t_capture);
        r.bytes = m->bytes;
        r.qp = m->qp;
        r.kind = m->kind;
        out.push_back(r);
    }
    return out;
}

namespace {

Result<void> mkdir_p(const std::string &dir) {
    if (dir.empty())
        return Err(EINVAL, "empty stats dir");
    std::string cur;
    size_t pos = 0;
    while (pos <= dir.size()) {
        size_t next = dir.find('/', pos);
        if (next == std::string::npos)
            next = dir.size();
        cur = dir.substr(0, next);
        if (!cur.empty() && ::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST)
            return Err(errno, "mkdir " + cur + ": " + std::strerror(errno));
        pos = next + 1;
    }
    return Ok();
}

} // namespace

Result<std::unique_ptr<StatsCsvWriter>>
StatsCsvWriter::create(const std::string &dir, uint64_t wall_time_s, size_t wake_threshold) {
    if (auto r = mkdir_p(dir); !r)
        return r.error();
    const time_t t = static_cast<time_t>(wall_time_s);
    struct tm tmv;
    if (::localtime_r(&t, &tmv) == nullptr)
        return Err(EINVAL, "localtime_r failed");
    char name[64];
    std::strftime(name, sizeof name, "stats-%Y%m%d-%H%M%S.csv", &tmv);

    std::unique_ptr<StatsCsvWriter> w(new StatsCsvWriter());
    w->path_ = dir + (dir.back() == '/' ? "" : "/") + name;
    const int fd = ::open(w->path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return Err(errno, "open " + w->path_ + ": " + std::strerror(errno));
    w->fp_ = ::fdopen(fd, "w");
    if (!w->fp_) {
        const int e = errno;
        ::close(fd);
        return Err(e, "fdopen " + w->path_ + ": " + std::strerror(e));
    }
    std::fprintf(w->fp_, "%s\n", csv_header().c_str());
    std::fflush(w->fp_);
    w->wake_threshold_ = wake_threshold;
    w->queue_.reserve(kQueueCap);
    w->thr_ = std::thread([p = w.get()] { p->run(); });
    return w;
}

StatsCsvWriter::~StatsCsvWriter() { close(); }

void StatsCsvWriter::push(const CsvRow &r) {
    bool wake = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (queue_.size() >= kQueueCap) {
            ++dropped_;
            return;
        }
        queue_.push_back(r); // capacity reserved: no allocation
        wake = queue_.size() >= wake_threshold_;
    }
    if (wake)
        cv_.notify_one();
}

uint64_t StatsCsvWriter::dropped() const {
    std::lock_guard<std::mutex> lk(mu_);
    return dropped_;
}

void StatsCsvWriter::drain_to_file(std::vector<CsvRow> &batch) {
    for (const CsvRow &r : batch)
        std::fprintf(fp_, "%s\n", format_csv_row(r).c_str());
    std::fflush(fp_);
    batch.clear();
}

void StatsCsvWriter::run() {
    std::vector<CsvRow> batch;
    batch.reserve(kQueueCap);
    std::unique_lock<std::mutex> lk(mu_);
    while (!stop_) {
        cv_.wait_for(lk, std::chrono::seconds(1),
                     [this] { return stop_ || queue_.size() >= wake_threshold_; });
        batch.swap(queue_); // queue_ keeps batch's reserved capacity
        lk.unlock();
        drain_to_file(batch);
        lk.lock();
    }
    batch.swap(queue_);
    lk.unlock();
    drain_to_file(batch);
}

void StatsCsvWriter::close() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!fp_)
            return;
        stop_ = true;
    }
    cv_.notify_all();
    if (thr_.joinable())
        thr_.join();
    std::fclose(fp_);
    fp_ = nullptr;
}

} // namespace maya
