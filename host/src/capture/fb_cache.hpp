#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <unordered_map>

namespace maya {

struct FbMeta {
    uint32_t width = 0, height = 0, fourcc = 0, num_planes = 1;
    uint64_t modifier = 0;
    uint32_t pitch[4]{}, offset[4]{};
};

// LRU cache of fb_id -> dmabuf fd. Owns the fds (closed via `closer`).
class FbCache {
  public:
    struct Entry {
        int fd;
        FbMeta meta;
    };
    static void default_close(int fd);

    explicit FbCache(size_t capacity = 4, std::function<void(int)> closer = default_close);
    ~FbCache();
    FbCache(const FbCache &) = delete;
    FbCache &operator=(const FbCache &) = delete;
    FbCache(FbCache &&o) noexcept;
    FbCache &operator=(FbCache &&) = delete;

    void set_on_evict(std::function<void(uint32_t fb_id)> cb) { on_evict_ = std::move(cb); }
    const Entry *find(uint32_t fb_id);                     // moves entry to MRU
    void insert(uint32_t fb_id, int fd, FbMeta meta = {}); // takes fd ownership
    void clear(); // closer + on_evict for every entry; the destructor only calls closer
    size_t size() const { return map_.size(); }

  private:
    struct Node {
        uint32_t fb_id;
        Entry entry;
    };
    void evict(std::list<Node>::iterator it, bool notify);

    size_t capacity_;
    std::function<void(int)> closer_;
    std::function<void(uint32_t)> on_evict_;
    std::list<Node> lru_; // front = most recently used
    std::unordered_map<uint32_t, std::list<Node>::iterator> map_;
};

} // namespace maya
