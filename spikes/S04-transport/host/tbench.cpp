// S04 transport bench (THROWAWAY spike). adb reverse TCP vs Android Open Accessory (libusb).
// Wire protocol: see README.md.
#include <libusb-1.0/libusb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

extern char** environ;

// ---------------------------------------------------------------- common
static uint64_t now_us() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000000ull + uint64_t(ts.tv_nsec) / 1000;
}
static void sleep_until_us(uint64_t t) {
  timespec ts;
  ts.tv_sec = time_t(t / 1000000ull);
  ts.tv_nsec = long((t % 1000000ull) * 1000ull);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

static int g_timeout_ms = 60000;

constexpr size_t HDR = 16;
constexpr uint32_t LAST_BIT = 1u << 27;
constexpr uint32_t SEQ_MASK = 0x07FFFFFFu;  // low 27 bits (bit 27 = last flag)
constexpr uint32_t ACK_MAGIC = 0x4B434100u;
constexpr size_t PAT_SIZE = 4u << 20;
constexpr size_t SINGLE_PIECE = 1u << 20;

static inline uint8_t pat(size_t i) { return uint8_t(i * 31u + 7u); }
static std::vector<uint8_t> g_pat;
static void init_pattern() {
  g_pat.resize(PAT_SIZE);
  for (size_t i = 0; i < PAT_SIZE; i++) g_pat[i] = pat(i);
}

static void put_le32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (8 * i)); }
static void put_le64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = uint8_t(v >> (8 * i)); }
static uint32_t get_le32(const uint8_t* p) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= uint32_t(p[i]) << (8 * i); return v; }
static uint64_t get_le64(const uint8_t* p) { uint64_t v = 0; for (int i = 0; i < 8; i++) v |= uint64_t(p[i]) << (8 * i); return v; }

static void put_hdr(uint8_t* p, uint32_t len, int channel, uint32_t seq, bool last, uint64_t t_us) {
  put_le32(p, len);
  put_le32(p + 4, (uint32_t(channel) << 28) | (seq & SEQ_MASK) | (last ? LAST_BIT : 0));
  put_le64(p + 8, t_us);
}
static uint32_t ack_key(int channel, uint32_t seq) { return (uint32_t(channel) << 28) | (seq & SEQ_MASK); }

// ---------------------------------------------------------------- ACK table / parser
struct AckInfo { uint64_t recv_us = 0, t_send_us = 0; };

class AckTable {
 public:
  void put(uint32_t id, uint64_t t_send, uint64_t recv) {
    std::lock_guard<std::mutex> l(m_);
    map_[id & ~LAST_BIT] = {recv, t_send};
    cv_.notify_all();
  }
  void fail(const std::string& msg) {
    std::lock_guard<std::mutex> l(m_);
    if (!failed_) { failed_ = true; err_ = msg; }
    cv_.notify_all();
  }
  AckInfo wait(uint32_t key, int timeout_ms = -1) {
    if (timeout_ms < 0) timeout_ms = g_timeout_ms;
    std::unique_lock<std::mutex> l(m_);
    auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      auto it = map_.find(key);
      if (it != map_.end()) { AckInfo a = it->second; map_.erase(it); return a; }
      if (failed_) throw std::runtime_error("transport failed: " + err_);
      if (cv_.wait_until(l, dl) == std::cv_status::timeout && map_.find(key) == map_.end())
        throw std::runtime_error("timeout (" + std::to_string(timeout_ms / 1000) +
                                 " s) waiting for ACK ch=" + std::to_string(key >> 28) +
                                 " seq=" + std::to_string(key & SEQ_MASK) + " - is the tablet app connected and running?");
    }
  }
 private:
  std::mutex m_;
  std::condition_variable cv_;
  std::unordered_map<uint32_t, AckInfo> map_;
  bool failed_ = false;
  std::string err_;
};

// Reassembles 16-byte ACKs from an arbitrary byte stream (multiple / partial per read).
class AckParser {
 public:
  void feed(const uint8_t* p, size_t n, uint64_t recv_us, AckTable& t) {
    while (n) {
      size_t take = std::min(n, 16 - have_);
      memcpy(buf_ + have_, p, take);
      have_ += take; p += take; n -= take;
      if (have_ == 16) {
        have_ = 0;
        uint32_t magic = get_le32(buf_);
        if ((magic & 0xFFFFFF00u) != ACK_MAGIC) { t.fail("bad ACK magic 0x" + hex(magic)); return; }
        t.put(get_le32(buf_ + 4), get_le64(buf_ + 8), recv_us);
      }
    }
  }
 private:
  static std::string hex(uint32_t v) { char b[16]; snprintf(b, sizeof b, "%08x", v); return b; }
  uint8_t buf_[16];
  size_t have_ = 0;
};

// ---------------------------------------------------------------- transports
struct Transport {
  AckTable acks;
  virtual ~Transport() = default;
  virtual void send_video(uint32_t seq, size_t size, size_t chunk, uint64_t t0) = 0;
  virtual void send_control(uint32_t seq, size_t size, uint64_t t0) = 0;
  virtual std::string describe() const = 0;
};

static void write_iov_all(int fd, iovec* iov, int cnt) {
  while (cnt > 0) {
    ssize_t w = writev(fd, iov, cnt);
    if (w < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error(std::string("socket write failed: ") + strerror(errno) +
                               (errno == EAGAIN ? " (send timeout - tablet not reading?)" : ""));
    }
    size_t rem = size_t(w);
    while (cnt > 0 && rem >= iov->iov_len) { rem -= iov->iov_len; iov++; cnt--; }
    if (cnt > 0 && rem) { iov->iov_base = static_cast<char*>(iov->iov_base) + rem; iov->iov_len -= rem; }
  }
}
static void write_all(int fd, const void* p, size_t n) {
  iovec v{const_cast<void*>(p), n};
  write_iov_all(fd, &v, 1);
}

static size_t eff_chunk(size_t size, size_t chunk) { return (chunk == 0 || chunk >= size) ? size : chunk; }

// adb mode: two sockets. Video chunks = separate writev() calls. ACKs return on control socket.
class AdbTransport : public Transport {
 public:
  AdbTransport(int vfd, int cfd) : vfd_(vfd), cfd_(cfd) {
    set_opts(vfd_); set_opts(cfd_);
    rd_ = std::thread([this] { reader(); });
  }
  ~AdbTransport() override {
    stop_ = true;
    shutdown(vfd_, SHUT_RDWR); shutdown(cfd_, SHUT_RDWR);
    rd_.join();
    close(vfd_); close(cfd_);
  }
  std::string describe() const override { return "adb (TCP via adb reverse)"; }
  void send_video(uint32_t seq, size_t size, size_t chunk, uint64_t t0) override {
    size_t ce = eff_chunk(size, chunk);
    for (size_t off = 0; off < size; off += ce) {
      size_t n = std::min(ce, size - off);
      uint8_t h[HDR];
      put_hdr(h, uint32_t(n), 0, seq, off + n == size, t0);
      iovec iov[2] = {{h, HDR}, {g_pat.data() + off, n}};
      write_iov_all(vfd_, iov, 2);
    }
  }
  void send_control(uint32_t seq, size_t size, uint64_t t0) override {
    uint8_t h[HDR];
    put_hdr(h, uint32_t(size), 1, seq, true, t0);
    iovec iov[2] = {{h, HDR}, {g_pat.data(), size}};
    std::lock_guard<std::mutex> l(cm_);
    write_iov_all(cfd_, iov, 2);
  }
 private:
  static void set_opts(int fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);  // fails harmlessly on unix sockets
    timeval tv{g_timeout_ms / 1000, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  }
  void reader() {
    AckParser ap;
    std::vector<uint8_t> buf(16384);
    for (;;) {
      ssize_t r = read(cfd_, buf.data(), buf.size());
      uint64_t t = now_us();
      if (r > 0) { ap.feed(buf.data(), size_t(r), t, acks); continue; }
      if (r < 0 && errno == EINTR) continue;
      if (!stop_) acks.fail(r == 0 ? "control socket closed by tablet" : std::string("control read: ") + strerror(errno));
      return;
    }
  }
  int vfd_, cfd_;
  std::mutex cm_;
  std::atomic<bool> stop_{false};
  std::thread rd_;
};

// Single multiplexed byte pipe (AOA bulk OUT/IN, or a socketpair in --selftest).
// Writer path: pending control messages are interleaved between video chunks (chunked mode);
// in single-write mode (chunk==0) control waits until the whole video message is written (HOL).
class MuxTransport : public Transport {
 public:
  void send_video(uint32_t seq, size_t size, size_t chunk, uint64_t t0) override {
    bool single = chunk == 0;
    size_t ce = eff_chunk(size, chunk);
    wmu_.lock();
    try {
      for (size_t off = 0; off < size; off += ce) {
        size_t n = std::min(ce, size - off);
        if (!single) flush_ctrl_locked();
        vbuf_.resize(HDR + n);
        put_hdr(vbuf_.data(), uint32_t(n), 0, seq, off + n == size, t0);
        memcpy(vbuf_.data() + HDR, g_pat.data() + off, n);
        raw_write(vbuf_.data(), HDR + n, single ? SINGLE_PIECE : HDR + n);
      }
    } catch (...) { wmu_.unlock(); throw; }
    wmu_.unlock();
    pump();
  }
  void send_control(uint32_t seq, size_t size, uint64_t t0) override {
    {
      std::lock_guard<std::mutex> l(cq_m_);
      cq_.push_back({seq, size, t0});
    }
    pump();
  }
 protected:
  virtual void raw_write(const uint8_t* p, size_t n, size_t piece_max) = 0;
  AckParser parser_;
 private:
  struct Ctl { uint32_t seq; size_t size; uint64_t t0; };
  void flush_ctrl_locked() {
    std::deque<Ctl> q;
    { std::lock_guard<std::mutex> l(cq_m_); q.swap(cq_); }
    for (auto& c : q) {
      cbuf_.resize(HDR + c.size);
      put_hdr(cbuf_.data(), uint32_t(c.size), 1, c.seq, true, c.t0);
      memcpy(cbuf_.data() + HDR, g_pat.data(), c.size);
      raw_write(cbuf_.data(), cbuf_.size(), cbuf_.size());
    }
  }
  // Whoever fails try_lock relies on the holder re-checking the queue after unlocking.
  void pump() {
    for (;;) {
      if (!wmu_.try_lock()) return;
      try { flush_ctrl_locked(); } catch (...) { wmu_.unlock(); throw; }
      wmu_.unlock();
      std::lock_guard<std::mutex> l(cq_m_);
      if (cq_.empty()) return;
    }
  }
  std::mutex wmu_, cq_m_;
  std::deque<Ctl> cq_;
  std::vector<uint8_t> vbuf_, cbuf_;
};

// Selftest pipe: one socketpair end acts as the "USB" pipe.
class FdMux : public MuxTransport {
 public:
  explicit FdMux(int fd) : fd_(fd) { rd_ = std::thread([this] { reader(); }); }
  ~FdMux() override { stop_ = true; shutdown(fd_, SHUT_RDWR); rd_.join(); close(fd_); }
  std::string describe() const override { return "mux loopback (selftest)"; }
 protected:
  void raw_write(const uint8_t* p, size_t n, size_t) override { write_all(fd_, p, n); }
 private:
  void reader() {
    std::vector<uint8_t> buf(16384);
    for (;;) {
      ssize_t r = read(fd_, buf.data(), buf.size());
      uint64_t t = now_us();
      if (r > 0) { parser_.feed(buf.data(), size_t(r), t, acks); continue; }
      if (r < 0 && errno == EINTR) continue;
      if (!stop_) acks.fail("pipe closed");
      return;
    }
  }
  int fd_;
  std::atomic<bool> stop_{false};
  std::thread rd_;
};

// ---------------------------------------------------------------- AOA / libusb
static const char* kAoaStrings[6] = {"MayaMirror", "Bench", "maya bench", "1", "", "0"};
static const char* kAoaNames[6] = {"manufacturer", "model", "description", "version", "uri", "serial"};

static bool is_accessory_pid(uint16_t vid, uint16_t pid) { return vid == 0x18d1 && (pid == 0x2d00 || pid == 0x2d01); }

static const char* speed_name(int s) {
  switch (s) {
    case LIBUSB_SPEED_LOW: return "1.5 Mbps (low)";
    case LIBUSB_SPEED_FULL: return "12 Mbps (full)";
    case LIBUSB_SPEED_HIGH: return "480 Mbps (high, USB2)";
    case LIBUSB_SPEED_SUPER: return "5 Gbps (super)";
    case LIBUSB_SPEED_SUPER_PLUS: return "10 Gbps (super+)";
    default: return "unknown";
  }
}

static std::string dev_serial(libusb_device* d, const libusb_device_descriptor& dd) {
  libusb_device_handle* h = nullptr;
  if (libusb_open(d, &h) != 0) return "";
  unsigned char s[128] = {0};
  std::string out;
  if (dd.iSerialNumber && libusb_get_string_descriptor_ascii(h, dd.iSerialNumber, s, sizeof s) > 0) out = reinterpret_cast<char*>(s);
  libusb_close(h);
  return out;
}

// returns protocol version, or -1 on failure
static int aoa_get_protocol(libusb_device_handle* h) {
  uint8_t buf[2] = {0, 0};
  int r = libusb_control_transfer(h, 0xC0, 51, 0, 0, buf, 2, 2000);
  if (r != 2) {
    fprintf(stderr, "[aoa] GET_PROTOCOL failed: %s\n", r < 0 ? libusb_error_name(r) : "short response");
    return -1;
  }
  return buf[0] | (buf[1] << 8);
}

static int run_probe(const std::string& serial) {
  libusb_context* ctx = nullptr;
  if (libusb_init(&ctx) != 0) { fprintf(stderr, "libusb_init failed\n"); return 1; }
  libusb_device** list;
  ssize_t n = libusb_get_device_list(ctx, &list);
  printf("[probe] looking for USB devices with VID 17ef (Lenovo) / 18d1 (accessory) ; wanted serial=%s\n", serial.c_str());
  int found = 0;
  for (ssize_t i = 0; i < n; i++) {
    libusb_device_descriptor dd;
    if (libusb_get_device_descriptor(list[i], &dd) != 0) continue;
    if (dd.idVendor != 0x17ef && dd.idVendor != 0x18d1) continue;
    found++;
    std::string ser = dev_serial(list[i], dd);
    printf("[probe] bus %d addr %d  %04x:%04x  serial='%s'  speed=%s\n", libusb_get_bus_number(list[i]),
           libusb_get_device_address(list[i]), dd.idVendor, dd.idProduct, ser.c_str(),
           speed_name(libusb_get_device_speed(list[i])));
    if (is_accessory_pid(dd.idVendor, dd.idProduct)) { printf("        already in accessory mode (handshake would be skipped)\n"); continue; }
    if (ser != serial) { printf("        serial does not match, not queried\n"); continue; }
    libusb_device_handle* h;
    int r = libusb_open(list[i], &h);
    if (r != 0) { printf("        open failed: %s\n", libusb_error_name(r)); continue; }
    int v = aoa_get_protocol(h);
    if (v >= 0) printf("        AOA protocol version (request 51) = %d\n", v);
    libusb_close(h);
  }
  if (!found) printf("[probe] no matching devices\n");
  libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  return 0;
}

class AoaUsb : public MuxTransport {
 public:
  explicit AoaUsb(const std::string& serial) {
    if (libusb_init(&ctx_) != 0) throw std::runtime_error("libusb_init failed");
    libusb_device* acc = find_accessory();
    if (acc) {
      printf("[aoa] device already in accessory mode, skipping handshake\n");
    } else {
      handshake(serial);
      printf("[aoa] waiting for re-enumeration as 18d1:2d00/2d01 ...\n");
      for (int i = 0; i < 75 && !acc; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        acc = find_accessory();
      }
      if (!acc) throw std::runtime_error("device did not re-enumerate in accessory mode within 15 s");
    }
    open_accessory(acc);
    rd_ = std::thread([this] { reader(); });
  }
  ~AoaUsb() override {
    stop_ = true;
    if (rd_.joinable()) rd_.join();
    if (h_) { libusb_release_interface(h_, iface_); libusb_close(h_); }
    if (devlist_) libusb_free_device_list(devlist_, 1);
    if (ctx_) libusb_exit(ctx_);
  }
  std::string describe() const override { return "aoa (libusb bulk), " + speed_; }
 protected:
  void raw_write(const uint8_t* p, size_t n, size_t piece_max) override {
    size_t off = 0;
    while (off < n) {
      int len = int(std::min(n - off, piece_max));
      int xfer = 0;
      int r = libusb_bulk_transfer(h_, ep_out_, const_cast<uint8_t*>(p + off), len, &xfer, unsigned(g_timeout_ms));
      off += size_t(xfer);
      if (r == 0 || (r == LIBUSB_ERROR_TIMEOUT && xfer > 0)) continue;
      throw std::runtime_error(std::string("bulk OUT failed: ") + libusb_error_name(r) +
                               (r == LIBUSB_ERROR_TIMEOUT ? " (tablet not reading - app running?)" : ""));
    }
  }
 private:
  libusb_device* find_accessory() {
    if (devlist_) { libusb_free_device_list(devlist_, 1); devlist_ = nullptr; }
    ssize_t n = libusb_get_device_list(ctx_, &devlist_);
    for (ssize_t i = 0; i < n; i++) {
      libusb_device_descriptor dd;
      if (libusb_get_device_descriptor(devlist_[i], &dd) == 0 && is_accessory_pid(dd.idVendor, dd.idProduct)) {
        printf("[aoa] found accessory device %04x:%04x bus %d addr %d\n", dd.idVendor, dd.idProduct,
               libusb_get_bus_number(devlist_[i]), libusb_get_device_address(devlist_[i]));
        return devlist_[i];
      }
    }
    return nullptr;
  }
  void handshake(const std::string& serial) {
    libusb_device** list;
    ssize_t n = libusb_get_device_list(ctx_, &list);
    libusb_device_handle* h = nullptr;
    for (ssize_t i = 0; i < n && !h; i++) {
      libusb_device_descriptor dd;
      if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != 0x17ef) continue;
      std::string ser = dev_serial(list[i], dd);
      printf("[aoa] candidate %04x:%04x serial='%s'\n", dd.idVendor, dd.idProduct, ser.c_str());
      if (serial != "any" && ser != serial) continue;
      int r = libusb_open(list[i], &h);
      if (r != 0) { fprintf(stderr, "[aoa] open failed: %s\n", libusb_error_name(r)); h = nullptr; }
    }
    libusb_free_device_list(list, 1);
    if (!h) throw std::runtime_error("no 17ef device with serial '" + serial + "' found/openable (is the tablet connected?)");
    int ver = aoa_get_protocol(h);
    printf("[aoa] GET_PROTOCOL (51) -> version %d\n", ver);
    if (ver < 1) { libusb_close(h); throw std::runtime_error("device does not support AOA"); }
    for (int i = 0; i < 6; i++) {
      size_t l = strlen(kAoaStrings[i]) + 1;
      int r = libusb_control_transfer(h, 0x40, 52, 0, uint16_t(i), reinterpret_cast<unsigned char*>(const_cast<char*>(kAoaStrings[i])),
                                      uint16_t(l), 2000);
      printf("[aoa] SEND_STRING (52) idx %d %-12s = \"%s\" -> %s\n", i, kAoaNames[i], kAoaStrings[i], r == int(l) ? "ok" : libusb_error_name(r));
      if (r != int(l)) { libusb_close(h); throw std::runtime_error("SEND_STRING failed"); }
    }
    int r = libusb_control_transfer(h, 0x40, 53, 0, 0, nullptr, 0, 2000);
    printf("[aoa] START (53) -> %s\n", r == 0 ? "ok" : libusb_error_name(r));
    libusb_close(h);
    if (r != 0) throw std::runtime_error("START failed");
  }
  void open_accessory(libusb_device* dev) {
    int r = libusb_open(dev, &h_);
    if (r != 0) throw std::runtime_error(std::string("open accessory device: ") + libusb_error_name(r));
    speed_ = speed_name(libusb_get_device_speed(dev));
    libusb_config_descriptor* cfg;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0) throw std::runtime_error("no config descriptor");
    int best = -1;
    for (int i = 0; i < cfg->bNumInterfaces && best < 0; i++) {
      const libusb_interface_descriptor& id = cfg->interface[i].altsetting[0];
      if (id.bInterfaceClass == 0xff && id.bInterfaceSubClass == 0x42 && id.bInterfaceProtocol == 0x01) continue;  // adb
      uint8_t in = 0, out = 0;
      for (int e = 0; e < id.bNumEndpoints; e++) {
        const libusb_endpoint_descriptor& ed = id.endpoint[e];
        if ((ed.bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK) continue;
        (ed.bEndpointAddress & 0x80 ? in : out) = ed.bEndpointAddress;
      }
      if (in && out) { best = id.bInterfaceNumber; ep_in_ = in; ep_out_ = out; }
    }
    libusb_free_config_descriptor(cfg);
    if (best < 0) throw std::runtime_error("no bulk IN+OUT interface found on accessory device");
    iface_ = best;
    libusb_set_auto_detach_kernel_driver(h_, 1);
    r = libusb_claim_interface(h_, iface_);
    if (r != 0) throw std::runtime_error(std::string("claim interface: ") + libusb_error_name(r));
    printf("[aoa] claimed interface %d, bulk IN 0x%02x, bulk OUT 0x%02x, speed %s\n", iface_, ep_in_, ep_out_, speed_.c_str());
  }
  void reader() {
    std::vector<uint8_t> buf(65536);
    while (!stop_) {
      int xfer = 0;
      int r = libusb_bulk_transfer(h_, ep_in_, buf.data(), int(buf.size()), &xfer, 100);
      uint64_t t = now_us();
      if (getenv("TBENCH_DEBUG_IN") && (xfer > 0 || (r != 0 && r != LIBUSB_ERROR_TIMEOUT))) {
        static int dbg_n = 0;
        if (dbg_n++ < 20) {
          fprintf(stderr, "[aoa-in] r=%s xfer=%d first:", libusb_error_name(r), xfer);
          for (int i = 0; i < xfer && i < 16; i++) fprintf(stderr, " %02x", buf[size_t(i)]);
          fprintf(stderr, "\n");
        }
      }
      if (xfer > 0) parser_.feed(buf.data(), size_t(xfer), t, acks);
      if (r == 0 || r == LIBUSB_ERROR_TIMEOUT) continue;
      if (!stop_) acks.fail(std::string("bulk IN: ") + libusb_error_name(r));
      return;
    }
  }
  libusb_context* ctx_ = nullptr;
  libusb_device** devlist_ = nullptr;
  libusb_device_handle* h_ = nullptr;
  int iface_ = 0;
  uint8_t ep_in_ = 0, ep_out_ = 0;
  std::string speed_;
  std::atomic<bool> stop_{false};
  std::thread rd_;
};

// ---------------------------------------------------------------- adb setup
struct Opts {
  std::string mode = "adb", test = "all", out, serial = "HA2A6G5W", adb;
  size_t chunk = 65536;
  int samples = 500, rtt_count = 1000, cursor_n = 100, wait_s = 60;
  double duration = 30;
  bool selftest = false, probe = false, launch = false;
};

static int run_cmd(const std::vector<std::string>& args) {
  std::vector<char*> argv;
  for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid;
  if (posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return -1;
  int st = 0;
  waitpid(pid, &st, 0);
  return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int make_listener(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(uint16_t(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(fd, 1) != 0)
    throw std::runtime_error("bind/listen 127.0.0.1:" + std::to_string(port) + ": " + strerror(errno));
  return fd;
}

struct AdbReverseGuard {
  std::string adb, serial;
  ~AdbReverseGuard() {
    for (int p : {27183, 27184})
      run_cmd({adb, "-s", serial, "reverse", "--remove", "tcp:" + std::to_string(p)});
  }
};

static std::unique_ptr<Transport> make_adb(const Opts& o, std::unique_ptr<AdbReverseGuard>& guard) {
  int lv = make_listener(27183), lc = make_listener(27184);
  for (int p : {27183, 27184}) {
    std::string t = "tcp:" + std::to_string(p);
    int rc = run_cmd({o.adb, "-s", o.serial, "reverse", t, t});
    printf("[adb] %s -s %s reverse %s %s -> exit %d\n", o.adb.c_str(), o.serial.c_str(), t.c_str(), t.c_str(), rc);
    if (rc != 0) throw std::runtime_error("adb reverse failed (device not attached / adb path wrong?)");
  }
  guard.reset(new AdbReverseGuard{o.adb, o.serial});
  if (o.launch) {
    run_cmd({o.adb, "-s", o.serial, "shell", "input", "keyevent", "KEYCODE_WAKEUP"});
    int rc = run_cmd({o.adb, "-s", o.serial, "shell", "am", "start", "-S", "-n", "dev.mayamirror.bench/.BenchActivity", "--es", "mode", "adb"});
    printf("[adb] launched dev.mayamirror.bench -> exit %d\n", rc);
  }
  printf("waiting for tablet (video 127.0.0.1:27183, control 127.0.0.1:27184, up to %d s) ...\n", o.wait_s);
  fflush(stdout);
  int vfd = -1, cfd = -1;
  auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(o.wait_s);
  while (vfd < 0 || cfd < 0) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(dl - std::chrono::steady_clock::now()).count();
    if (left <= 0) throw std::runtime_error("timeout waiting for the tablet to connect to both ports");
    pollfd pf[2] = {{lv, POLLIN, 0}, {lc, POLLIN, 0}};
    if (poll(pf, 2, int(std::min<long>(left, 1000))) <= 0) continue;
    if (pf[0].revents & POLLIN) { vfd = accept(lv, nullptr, nullptr); printf("[adb] video connected\n"); }
    if (pf[1].revents & POLLIN) { cfd = accept(lc, nullptr, nullptr); printf("[adb] control connected\n"); }
  }
  close(lv); close(lc);
  return std::make_unique<AdbTransport>(vfd, cfd);
}

// ---------------------------------------------------------------- stats / results
struct Stats { size_t n = 0; double min = 0, mean = 0, p50 = 0, p90 = 0, p99 = 0, max = 0; };
static Stats calc(std::vector<double> v) {
  Stats s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  auto pc = [&](double p) { size_t i = size_t(std::ceil(p * double(v.size()))); return v[std::min(v.size() - 1, i ? i - 1 : 0)]; };
  s.n = v.size(); s.min = v.front(); s.max = v.back();
  double sum = 0; for (double x : v) sum += x;
  s.mean = sum / double(v.size());
  s.p50 = pc(0.50); s.p90 = pc(0.90); s.p99 = pc(0.99);
  return s;
}

struct Result {
  std::string name;
  std::vector<std::pair<std::string, double>> params, scalars;
  std::vector<std::pair<std::string, Stats>> stats;
  double cpu_pct = 0, wall_s = 0;
};

struct CpuMeter {
  double c0 = 0; uint64_t w0 = 0;
  static double cpu_s() {
    std::ifstream f("/proc/self/stat");
    std::string s; std::getline(f, s);
    size_t p = s.rfind(')');
    if (p == std::string::npos) return 0;
    std::istringstream is(s.substr(p + 2));
    std::string tok; double ut = 0, st = 0;
    for (int i = 0; i <= 12 && (is >> tok); i++) { if (i == 11) ut = atof(tok.c_str()); if (i == 12) st = atof(tok.c_str()); }
    return (ut + st) / double(sysconf(_SC_CLK_TCK));
  }
  void start() { c0 = cpu_s(); w0 = now_us(); }
  void finish(Result& r) const {
    r.wall_s = double(now_us() - w0) / 1e6;
    r.cpu_pct = r.wall_s > 0 ? 100.0 * (cpu_s() - c0) / r.wall_s : 0;
  }
};

// ---------------------------------------------------------------- tests
static std::atomic<uint32_t> g_vseq{0}, g_cseq{0};
static uint32_t next_vseq() { return g_vseq++ & SEQ_MASK; }
static uint32_t next_cseq() { return g_cseq++ & SEQ_MASK; }

static double lat_us(const AckInfo& a) { return double(int64_t(a.recv_us) - int64_t(a.t_send_us)); }

static Result test_rtt(Transport& t, const Opts& o) {
  Result r; r.name = "rtt"; r.params = {{"count", double(o.rtt_count)}, {"payload", 64}, {"interval_ms", 2}, {"chunk", double(o.chunk)}};
  CpuMeter cm; cm.start();
  std::vector<uint32_t> seqs;
  uint64_t next = now_us() + 5000;
  for (int i = 0; i < o.rtt_count; i++) {
    sleep_until_us(next); next += 2000;
    uint32_t s = next_cseq(); seqs.push_back(s);
    t.send_control(s, 64, now_us());
  }
  std::vector<double> lat;
  for (uint32_t s : seqs) lat.push_back(lat_us(t.acks.wait(ack_key(1, s))));
  cm.finish(r);
  r.stats.push_back({"rtt_us", calc(lat)});
  return r;
}

static Result test_burst_one(Transport& t, const Opts& o, size_t size) {
  Result r; r.name = "burst"; r.params = {{"size", double(size)}, {"samples", double(o.samples)}, {"chunk", double(o.chunk)}};
  CpuMeter cm; cm.start();
  std::vector<double> lat;
  for (int i = 0; i < o.samples; i++) {
    uint32_t s = next_vseq();
    uint64_t t0 = now_us();
    t.send_video(s, size, o.chunk, t0);
    lat.push_back(lat_us(t.acks.wait(ack_key(0, s))));
  }
  cm.finish(r);
  r.stats.push_back({"ack_latency_us", calc(lat)});
  return r;
}

static Result test_throughput(Transport& t, const Opts& o) {
  constexpr size_t BLK = 2u << 20; constexpr int WIN = 4;
  Result r; r.name = "throughput"; r.params = {{"duration_s", o.duration}, {"block", double(BLK)}, {"inflight", WIN}, {"chunk", double(o.chunk)}};
  CpuMeter cm; cm.start();
  std::vector<uint32_t> seqs;
  uint64_t t_start = now_us(), t_end = t_start;
  uint64_t stop_at = t_start + uint64_t(o.duration * 1e6);
  while (now_us() < stop_at) {
    if (seqs.size() >= size_t(WIN)) t_end = t.acks.wait(ack_key(0, seqs[seqs.size() - WIN])).recv_us;
    uint32_t s = next_vseq(); seqs.push_back(s);
    t.send_video(s, BLK, o.chunk, now_us());
  }
  for (size_t i = seqs.size() >= size_t(WIN) ? seqs.size() - WIN + 1 : 0; i < seqs.size(); i++) t_end = t.acks.wait(ack_key(0, seqs[i])).recv_us;
  cm.finish(r);
  double secs = double(t_end - t_start) / 1e6, bytes = double(seqs.size()) * double(BLK);
  r.scalars = {{"blocks", double(seqs.size())}, {"MB_per_s", bytes / 1e6 / secs}, {"MiB_per_s", bytes / 1048576.0 / secs}, {"elapsed_s", secs}};
  return r;
}

static Result test_cursor(Transport& t, const Opts& o) {
  constexpr size_t SZ = 2u << 20;
  Result r; r.name = "cursor"; r.params = {{"videos", double(o.cursor_n)}, {"video_size", double(SZ)}, {"ctrl_hz", 120}, {"chunk", double(o.chunk)}};
  CpuMeter cm; cm.start();
  std::atomic<bool> stop{false};
  std::vector<std::pair<uint32_t, uint64_t>> sent;
  std::string terr;
  std::thread ct([&] {
    try {
      uint64_t next = now_us();
      while (!stop) {
        sleep_until_us(next); next += 8333;
        if (stop) break;
        uint32_t s = next_cseq(); uint64_t t0 = now_us();
        sent.push_back({s, t0});
        t.send_control(s, 64, t0);
      }
    } catch (std::exception& e) { terr = e.what(); }
  });
  std::vector<std::pair<uint64_t, uint64_t>> iv;
  std::string verr;
  try {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    for (int i = 0; i < o.cursor_n; i++) {
      uint32_t s = next_vseq();
      uint64_t v0 = now_us();
      t.send_video(s, SZ, o.chunk, v0);
      uint64_t v1 = t.acks.wait(ack_key(0, s)).recv_us;
      iv.push_back({v0, v1});
      std::this_thread::sleep_for(std::chrono::milliseconds(30));  // idle gap
    }
  } catch (std::exception& e) { verr = e.what(); }
  stop = true; ct.join();
  if (!verr.empty()) throw std::runtime_error(verr);
  if (!terr.empty()) throw std::runtime_error("control thread: " + terr);
  std::vector<double> during, idle;
  for (auto& [s, t0] : sent) {
    double l = lat_us(t.acks.wait(ack_key(1, s)));
    bool in = false;
    for (auto& [a, b] : iv) if (t0 >= a && t0 <= b) { in = true; break; }
    (in ? during : idle).push_back(l);
  }
  cm.finish(r);
  r.stats.push_back({"ctrl_rtt_during_video_us", calc(during)});
  r.stats.push_back({"ctrl_rtt_idle_us", calc(idle)});
  std::vector<double> vd;
  for (auto& [a, b] : iv) vd.push_back(double(b - a));
  r.stats.push_back({"video_ack_latency_us", calc(vd)});
  return r;
}

static void run_tests(Transport& t, const Opts& o, std::vector<Result>& out) {
  bool all = o.test == "all";
  auto done = [&](Result r) { out.push_back(std::move(r)); };
  if (all || o.test == "rtt") done(test_rtt(t, o));
  if (all || o.test == "burst")
    for (size_t sz : {size_t(256000), size_t(1048576), size_t(2097152)}) done(test_burst_one(t, o, sz));
  if (all || o.test == "throughput") done(test_throughput(t, o));
  if (all || o.test == "cursor") done(test_cursor(t, o));
}

// ---------------------------------------------------------------- output
static std::string fmt(double v) { char b[64]; snprintf(b, sizeof b, "%.6g", v); return b; }
static std::string chunk_label(size_t c) { return (c % 1024 == 0) ? std::to_string(c / 1024) : "B" + std::to_string(c); }

static void print_table(const std::string& mode, const Opts& o, const std::string& desc, const std::vector<Result>& rs) {
  printf("\n== tbench  mode=%s  chunk=%zu  [%s]\n", mode.c_str(), o.chunk, desc.c_str());
  printf("%-34s %6s %10s %10s %10s %10s   %s\n", "test / metric (us)", "n", "p50", "p90", "p99", "max", "cpu%  wall_s");
  for (auto& r : rs) {
    std::string lab = r.name;
    for (auto& [k, v] : r.params) if (k == "size") lab += "_" + fmt(v);
    for (auto& [k, s] : r.stats)
      printf("%-34s %6zu %10.0f %10.0f %10.0f %10.0f   %5.1f %6.1f\n", (lab + ":" + k).c_str(), s.n, s.p50, s.p90, s.p99, s.max, r.cpu_pct, r.wall_s);
    if (!r.scalars.empty()) {
      printf("%-34s", (lab + ":").c_str());
      for (auto& [k, v] : r.scalars) printf(" %s=%.2f", k.c_str(), v);
      printf("   cpu=%.1f%% wall=%.1fs\n", r.cpu_pct, r.wall_s);
    }
  }
}

static void write_json(const std::string& path, const std::string& mode, const Opts& o, const std::string& desc, const std::vector<Result>& rs) {
  std::filesystem::path p(path);
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());
  std::ofstream f(path);
  f << "{\n  \"mode\": \"" << mode << "\", \"chunk\": " << o.chunk << ", \"transport\": \"" << desc << "\",\n  \"results\": [\n";
  for (size_t i = 0; i < rs.size(); i++) {
    auto& r = rs[i];
    f << "    {\"test\": \"" << r.name << "\", \"cpu_pct\": " << fmt(r.cpu_pct) << ", \"wall_s\": " << fmt(r.wall_s) << ", \"params\": {";
    for (size_t j = 0; j < r.params.size(); j++) f << (j ? ", " : "") << "\"" << r.params[j].first << "\": " << fmt(r.params[j].second);
    f << "}, \"scalars\": {";
    for (size_t j = 0; j < r.scalars.size(); j++) f << (j ? ", " : "") << "\"" << r.scalars[j].first << "\": " << fmt(r.scalars[j].second);
    f << "}, \"stats\": {";
    for (size_t j = 0; j < r.stats.size(); j++) {
      auto& s = r.stats[j].second;
      f << (j ? ", " : "") << "\"" << r.stats[j].first << "\": {\"n\": " << s.n << ", \"min\": " << fmt(s.min) << ", \"mean\": " << fmt(s.mean)
        << ", \"p50\": " << fmt(s.p50) << ", \"p90\": " << fmt(s.p90) << ", \"p99\": " << fmt(s.p99) << ", \"max\": " << fmt(s.max) << "}";
    }
    f << "}}" << (i + 1 < rs.size() ? "," : "") << "\n";
  }
  f << "  ]\n}\n";
  printf("wrote %s\n", path.c_str());
}

// ---------------------------------------------------------------- selftest (fake tablet)
struct Framer {
  struct Rec { uint32_t seq; size_t total; int chunks; };
  std::vector<std::string> errs;
  std::vector<Rec> recs;
  long ctrl_count = 0, interleaved = 0;
  std::function<void(uint32_t id, uint64_t ts)> ack;

  void feed(const uint8_t* p, size_t n) {
    while (n && !dead_) {
      if (!in_payload_) {
        size_t take = std::min(n, HDR - have_);
        memcpy(hb_ + have_, p, take); have_ += take; p += take; n -= take;
        if (have_ == HDR) {
          have_ = 0; len_ = get_le32(hb_); id_ = get_le32(hb_ + 4); ts_ = get_le64(hb_ + 8); pgot_ = 0;
          if (len_ > PAT_SIZE) { err("absurd len " + std::to_string(len_)); dead_ = true; return; }
          if (len_ == 0) finish(); else in_payload_ = true;
        }
      } else {
        size_t take = std::min(n, size_t(len_) - pgot_);
        size_t base = ((id_ >> 28) == 0 && vopen_) ? vtotal_ : (((id_ >> 28) == 0) ? 0 : 0);
        for (size_t i = 0; i < take; i++)
          if (p[i] != pat(base + pgot_ + i)) { err("payload mismatch"); break; }
        pgot_ += take; p += take; n -= take;
        if (pgot_ == len_) { in_payload_ = false; finish(); }
      }
    }
  }
 private:
  void err(const std::string& s) { if (errs.size() < 10) errs.push_back(s); }
  void finish() {
    int ch = int(id_ >> 28); bool last = id_ & LAST_BIT; uint32_t seq = id_ & SEQ_MASK;
    if (ch == 0) {
      if (!vopen_) { vopen_ = true; vseq_ = seq; vts_ = ts_; vfirst_ = len_; vtotal_ = 0; vchunks_ = 0; }
      else if (seq != vseq_) err("video seq changed mid-message");
      if (ts_ != vts_) err("t_send differs between chunks");
      if (!last && len_ != vfirst_) err("non-last chunk size differs");
      if (last && len_ > vfirst_) err("last chunk larger than first");
      vtotal_ += len_; vchunks_++;
      if (last) { recs.push_back({vseq_, vtotal_, vchunks_}); vopen_ = false; vtotal_ = 0; if (ack) ack(id_, ts_); }
    } else if (ch == 1) {
      if (!last) err("control without last bit");
      ctrl_count++;
      if (vopen_) interleaved++;
      if (ack) ack(id_, ts_);
    } else err("bad channel");
  }
  uint8_t hb_[HDR]; size_t have_ = 0, pgot_ = 0;
  uint32_t len_ = 0, id_ = 0; uint64_t ts_ = 0;
  bool in_payload_ = false, dead_ = false;
  bool vopen_ = false; uint32_t vseq_ = 0, vfirst_ = 0; uint64_t vts_ = 0; size_t vtotal_ = 0; int vchunks_ = 0;
};

struct AckOut { int fd; std::mutex m; };

struct FakeTablet {
  std::vector<std::unique_ptr<Framer>> fr;
  std::vector<std::thread> th;
  std::shared_ptr<AckOut> ao;
  void add(int rfd, Framer& f) {
    th.emplace_back([this, rfd, &f] {
      std::mt19937 rng(rfd);
      std::vector<uint8_t> buf(131072);
      for (;;) {
        size_t want = (rng() % 4 == 0) ? 1 + rng() % 40 : 1 + rng() % 100000;
        ssize_t r = read(rfd, buf.data(), std::min(want, buf.size()));
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; return; }
        f.feed(buf.data(), size_t(r));
      }
    });
  }
  Framer& mk() {
    fr.push_back(std::make_unique<Framer>());
    auto a = ao;
    fr.back()->ack = [a](uint32_t id, uint64_t ts) {
      uint8_t b[16];
      put_le32(b, ACK_MAGIC | (id >> 28)); put_le32(b + 4, id); put_le64(b + 8, ts);
      std::lock_guard<std::mutex> l(a->m);
      (void)!write(a->fd, b, 16);
    };
    return *fr.back();
  }
  void join() { for (auto& t : th) t.join(); }
};

static int selftest() {
  init_pattern();
  int fails = 0;
  auto check = [&](bool ok, const std::string& what) { printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what.c_str()); if (!ok) fails++; };

  printf("selftest: ACK parser (split / merged reads)\n");
  {
    AckTable tb; AckParser ap;
    uint8_t buf[48];
    for (int i = 0; i < 3; i++) { put_le32(buf + 16 * i, ACK_MAGIC | (i & 1)); put_le32(buf + 16 * i + 4, (uint32_t(i & 1) << 28) | uint32_t(100 + i) | (i == 0 ? LAST_BIT : 0)); put_le64(buf + 16 * i + 8, 1000 + uint64_t(i)); }
    size_t cuts[] = {1, 7, 9, 15, 3, 13};  // sums to 48
    size_t off = 0;
    for (size_t c : cuts) { ap.feed(buf + off, c, 5000, tb); off += c; }
    bool ok = true;
    try { for (int i = 0; i < 3; i++) { auto a = tb.wait(ack_key(i & 1, uint32_t(100 + i)), 50); ok &= a.t_send_us == 1000 + uint64_t(i) && a.recv_us == 5000; } } catch (...) { ok = false; }
    check(ok, "3 ACKs delivered in 6 odd-sized fragments (incl. last-bit masking)");
  }

  struct Cfg { bool mux; size_t chunk; };
  for (Cfg c : {Cfg{false, 65536}, Cfg{false, 0}, Cfg{false, 32768}, Cfg{true, 65536}, Cfg{true, 0}, Cfg{true, 131072}}) {
    printf("selftest: %s transport, chunk=%zu\n", c.mux ? "mux (AOA-style single pipe)" : "adb (two sockets)", c.chunk);
    Opts o; o.chunk = c.chunk; o.test = "all"; o.samples = 4; o.rtt_count = 60; o.duration = 0.5; o.cursor_n = 8;
    g_vseq = 0; g_cseq = 0;
    FakeTablet ft; std::vector<Result> rs; std::string err;
    std::unique_ptr<Framer> dummy;
    std::vector<Framer*> frs;
    {
      std::unique_ptr<Transport> tr;
      if (c.mux) {
        int sp[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
        ft.ao = std::make_shared<AckOut>(); ft.ao->fd = sp[1];
        Framer& f = ft.mk(); frs.push_back(&f); ft.add(sp[1], f);
        tr = std::make_unique<FdMux>(sp[0]);
      } else {
        int v[2], k[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, v); socketpair(AF_UNIX, SOCK_STREAM, 0, k);
        ft.ao = std::make_shared<AckOut>(); ft.ao->fd = k[1];
        Framer& fv = ft.mk(); Framer& fc = ft.mk(); frs = {&fv, &fc};
        ft.add(v[1], fv); ft.add(k[1], fc);
        tr = std::make_unique<AdbTransport>(v[0], k[0]);
      }
      try { run_tests(*tr, o, rs); } catch (std::exception& e) { err = e.what(); }
    }  // transport destroyed -> sockets closed -> fake threads exit
    ft.join();
    check(err.empty(), "all tests ran" + (err.empty() ? "" : ": " + err));
    std::string ferr; size_t nvid = 0; long nctrl = 0, inter = 0; bool shape = true;
    size_t expected_sizes[] = {256000, 1048576, 2097152};
    for (Framer* f : frs) {
      for (auto& e : f->errs) ferr += e + "; ";
      nctrl += f->ctrl_count; inter += f->interleaved;
      for (auto& r : f->recs) {
        nvid++;
        bool sz_ok = std::find(std::begin(expected_sizes), std::end(expected_sizes), r.total) != std::end(expected_sizes);
        size_t ce = eff_chunk(r.total, c.chunk);
        shape &= sz_ok && size_t(r.chunks) == (r.total + ce - 1) / ce;
      }
    }
    check(ferr.empty(), "framing/pattern/last-bit/t_send consistency" + (ferr.empty() ? "" : ": " + ferr));
    check(shape, "every video message has ceil(size/chunk) chunks, last flag only on final chunk");
    size_t b_expect = 3 * size_t(o.samples);
    size_t thr_blocks = 0, cur = 0;
    for (auto& r : rs) { if (r.name == "throughput") thr_blocks = size_t(r.scalars[0].second); }
    (void)cur;
    check(nvid == b_expect + thr_blocks + size_t(o.cursor_n), "video message count == " + std::to_string(nvid) + " (burst " + std::to_string(b_expect) + " + thr " + std::to_string(thr_blocks) + " + cursor " + std::to_string(o.cursor_n) + ")");
    check(nctrl >= o.rtt_count, "control messages received by tablet: " + std::to_string(nctrl));
    printf("    info: control msgs that arrived while a video message was mid-flight: %ld\n", inter);
    if (c.mux && c.chunk == 0) check(inter == 0, "single-write mode never interleaves control (HOL)");
    for (auto& r : rs) if (r.name == "throughput") printf("    info: throughput %.0f MB/s\n", r.scalars[1].second);
  }
  printf("\nSELFTEST %s (%d failure(s))\n", fails ? "FAILED" : "PASSED", fails);
  return fails ? 1 : 0;
}

// ---------------------------------------------------------------- main
static void usage() {
  fprintf(stderr,
          "usage: tbench --mode adb|aoa --test rtt|burst|throughput|cursor|all [--chunk BYTES (0=single write, default 65536)]\n"
          "              [--samples N] [--out results/<name>.json] [--serial S] [--timeout SEC] [--duration SEC]\n"
          "              [--adb PATH] [--wait SEC] [--launch (adb mode: start the app after reverse)]\n"
          "       tbench --mode aoa --probe     (list devices + AOA protocol version, no handshake)\n"
          "       tbench --selftest\n");
}

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  Opts o;
  const char* home = getenv("HOME");
  o.adb = std::string(home ? home : "") + "/Android/Sdk/platform-tools/adb";
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto val = [&]() -> std::string { if (i + 1 >= argc) { usage(); exit(64); } return argv[++i]; };
    if (a == "--mode") o.mode = val();
    else if (a == "--test") o.test = val();
    else if (a == "--chunk") o.chunk = size_t(atoll(val().c_str()));
    else if (a == "--samples") o.samples = atoi(val().c_str());
    else if (a == "--out") o.out = val();
    else if (a == "--serial") o.serial = val();
    else if (a == "--timeout") g_timeout_ms = atoi(val().c_str()) * 1000;
    else if (a == "--wait") o.wait_s = atoi(val().c_str());
    else if (a == "--duration") o.duration = atof(val().c_str());
    else if (a == "--adb") o.adb = val();
    else if (a == "--probe") o.probe = true;
    else if (a == "--launch") o.launch = true;
    else if (a == "--selftest") o.selftest = true;
    else { usage(); return 64; }
  }
  if (o.selftest) return selftest();
  if (o.probe) return run_probe(o.serial);
  if ((o.mode != "adb" && o.mode != "aoa") || (o.test != "all" && o.test != "rtt" && o.test != "burst" && o.test != "throughput" && o.test != "cursor")) { usage(); return 64; }
  init_pattern();
  std::vector<Result> rs;
  std::string desc;
  int rc = 0;
  try {
    std::unique_ptr<AdbReverseGuard> guard;
    std::unique_ptr<Transport> tr;
    if (o.mode == "adb") tr = make_adb(o, guard);
    else tr = std::make_unique<AoaUsb>(o.serial);
    desc = tr->describe();
    printf("connected: %s\n", desc.c_str());
    try { run_tests(*tr, o, rs); } catch (std::exception& e) { fprintf(stderr, "ERROR: %s\n", e.what()); rc = 2; }
  } catch (std::exception& e) { fprintf(stderr, "ERROR: %s\n", e.what()); rc = 2; }
  if (!rs.empty()) {
    print_table(o.mode, o, desc, rs);
    if (o.out.empty()) o.out = "results/" + o.mode + "-" + o.test + "-chunk" + chunk_label(o.chunk) + ".json";
    write_json(o.out, o.mode, o, desc, rs);
  }
  return rc;
}
