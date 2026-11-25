#include "fb_cache.hpp"

#include <unistd.h>

#include <iterator>
#include <utility>

namespace maya {

void FbCache::default_close(int fd) { ::close(fd); }

FbCache::FbCache(size_t capacity, std::function<void(int)> closer)
    : capacity_(capacity == 0 ? 1 : capacity), closer_(std::move(closer)) {}

FbCache::FbCache(FbCache &&o) noexcept
    : capacity_(o.capacity_), closer_(std::move(o.closer_)), on_evict_(std::move(o.on_evict_)),
      lru_(std::move(o.lru_)), map_(std::move(o.map_)) {
    // Moved-from containers are only "valid but unspecified"; make them empty.
    o.lru_.clear();
    o.map_.clear();
}

FbCache::~FbCache() {
    for (auto &n : lru_) {
        if (closer_)
            closer_(n.entry.fd);
    }
}

void FbCache::evict(std::list<Node>::iterator it, bool notify) {
    const uint32_t id = it->fb_id;
    const int fd = it->entry.fd;
    map_.erase(id);
    lru_.erase(it);
    if (closer_)
        closer_(fd);
    if (notify && on_evict_)
        on_evict_(id);
}

const FbCache::Entry *FbCache::find(uint32_t fb_id) {
    auto m = map_.find(fb_id);
    if (m == map_.end())
        return nullptr;
    lru_.splice(lru_.begin(), lru_, m->second);
    return &m->second->entry;
}

void FbCache::insert(uint32_t fb_id, int fd, FbMeta meta) {
    if (auto m = map_.find(fb_id); m != map_.end())
        evict(m->second, true);
    while (map_.size() >= capacity_)
        evict(std::prev(lru_.end()), true);
    lru_.push_front(Node{fb_id, Entry{fd, meta}});
    map_[fb_id] = lru_.begin();
}

void FbCache::clear() {
    while (!lru_.empty())
        evict(std::prev(lru_.end()), true);
}

} // namespace maya
