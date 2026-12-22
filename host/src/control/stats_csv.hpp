#pragma once
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "clock_sync.hpp"
#include "maya_proto.h"
#include "result.hpp"

namespace maya {

struct FrameMeta {
    uint32_t seq;
    uint64_t t_capture_us;
    uint32_t bytes;
    uint8_t qp;
    char kind; // 'I', 'P' or 'R'
};

// 512 slots indexed by seq % 512, mutex-protected (written by the encode thread, read by the
// control thread).
class FrameMetaRing {
  public:
    static constexpr uint32_t kSlots = 512;
    void put(const FrameMeta &m);
    std::optional<FrameMeta> get(uint32_t seq) const;

  private:
    mutable std::mutex mu_;
    std::vector<FrameMeta> slots_ = std::vector<FrameMeta>(kSlots);
    std::vector<uint8_t> used_ = std::vector<uint8_t>(kSlots, 0);
};

struct CsvRow {
    uint32_t seq;
    uint64_t t_capture, t_recv, t_decoded, t_swap; // all on the host clock
    int64_t latency_us;                            // t_swap - t_capture
    uint32_t bytes;
    uint8_t qp;
    char kind;
};

std::string csv_header();
std::string format_csv_row(const CsvRow &r);

// Converts the client samples of one STATS message into CSV rows. At most 32 samples are read.
// Only samples with seq newer than `last_seq` (wrap-safe int32 difference) are emitted, so the
// overlapping windows of consecutive STATS messages are de-duplicated. The caller initialises
// `last_seq` to UINT32_MAX (= "seq -1") so that seq 0 is accepted. Nothing is emitted (and
// `last_seq` is left alone) while the clock is not valid. Samples with t_swap == 0 are skipped.
// `last_seq` only advances on a sample that matches a frame in `meta`; a sample without a match
// (evicted, or left over from an earlier connection) increments `unmatched`, once per STATS
// window that carries it.
std::vector<CsvRow> rows_from_stats(const MayaStats &st, const ClockSync &clock,
                                    const FrameMetaRing &meta, uint32_t &last_seq,
                                    uint64_t &unmatched);

class StatsCsvWriter {
  public:
    static constexpr size_t kQueueCap = 8192;
    // Creates `dir` (mkdir -p) and stats-YYYYmmdd-HHMMSS.csv (local time, mode 0600) with the
    // header; an existing file is never overwritten ("-1", "-2", ... is appended). The writer
    // thread flushes every 1 s, or earlier once `wake_threshold` rows queue up.
    static Result<std::unique_ptr<StatsCsvWriter>>
    create(const std::string &dir, uint64_t wall_time_s, size_t wake_threshold = kQueueCap / 2);
    ~StatsCsvWriter();
    StatsCsvWriter(const StatsCsvWriter &) = delete;
    StatsCsvWriter &operator=(const StatsCsvWriter &) = delete;

    void push(const CsvRow &r); // short lock, no I/O; counts a drop when the queue is full
    uint64_t dropped() const;
    // Flushes that failed (disk full, ...); the first one is logged.
    uint64_t write_errors() const;
    std::string path() const { return path_; }
    void close(); // drains the queue, flushes and joins; idempotent

  private:
    StatsCsvWriter() = default;
    void run();
    void drain_to_file(std::vector<CsvRow> &batch);

    std::string path_;
    FILE *fp_ = nullptr;
    size_t wake_threshold_ = kQueueCap / 2;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::vector<CsvRow> queue_; // reserved to kQueueCap, never reallocates
    uint64_t dropped_ = 0;
    uint64_t write_errors_ = 0; // guarded by mu_
    bool stop_ = false;
    std::thread thr_;
};

} // namespace maya
