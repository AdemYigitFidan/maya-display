#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "fb_cache.hpp"

using maya::FbCache;
using maya::FbMeta;

namespace {
struct Fixture {
    std::vector<int> closed;
    std::vector<uint32_t> evicted;
    FbCache make(size_t cap) {
        FbCache c(cap, [this](int fd) { closed.push_back(fd); });
        c.set_on_evict([this](uint32_t id) { evicted.push_back(id); });
        return c;
    }
};
} // namespace

TEST(FbCache, InsertAndFind) {
    Fixture f;
    FbCache c = f.make(4);
    c.insert(7, 100);
    ASSERT_NE(c.find(7), nullptr);
    EXPECT_EQ(c.find(7)->fd, 100);
    EXPECT_EQ(c.find(8), nullptr);
}

TEST(FbCache, EvictsLeastRecentlyUsedAtCapacity) {
    Fixture f;
    FbCache c = f.make(4);
    for (uint32_t id = 1; id <= 4; ++id)
        c.insert(id, 99 + static_cast<int>(id));
    ASSERT_NE(c.find(1), nullptr);
    c.insert(5, 105);
    EXPECT_EQ(f.evicted, std::vector<uint32_t>{2});
    EXPECT_EQ(f.closed, std::vector<int>{101});
    EXPECT_EQ(c.find(2), nullptr);
    EXPECT_NE(c.find(1), nullptr);
}

TEST(FbCache, EvictCallbackReceivesFbId) {
    std::vector<int> closed;
    std::vector<uint32_t> evicted;
    size_t closed_at_callback = 0;
    FbCache c(1, [&](int fd) { closed.push_back(fd); });
    c.set_on_evict([&](uint32_t id) {
        closed_at_callback = closed.size();
        evicted.push_back(id);
    });
    c.insert(11, 100);
    c.insert(12, 101);
    EXPECT_EQ(evicted, std::vector<uint32_t>{11});
    EXPECT_EQ(closed_at_callback, 1u);
}

TEST(FbCache, ReinsertSameIdReplaces) {
    Fixture f;
    FbCache c = f.make(4);
    c.insert(7, 100);
    c.insert(7, 101);
    EXPECT_EQ(f.closed, std::vector<int>{100});
    EXPECT_EQ(f.evicted, std::vector<uint32_t>{7});
    EXPECT_EQ(c.find(7)->fd, 101);
    EXPECT_EQ(c.size(), 1u);
}

TEST(FbCache, ClearClosesAllAndNotifies) {
    Fixture f;
    FbCache c = f.make(4);
    c.insert(1, 100);
    c.insert(2, 101);
    c.insert(3, 102);
    c.clear();
    EXPECT_EQ(f.closed.size(), 3u);
    EXPECT_EQ(f.evicted.size(), 3u);
    EXPECT_EQ(c.size(), 0u);
}

TEST(FbCache, DestructorClosesWithoutCallback) {
    Fixture f;
    {
        FbCache c = f.make(4);
        c.insert(1, 100);
        c.insert(2, 101);
    }
    EXPECT_EQ(f.closed.size(), 2u);
    EXPECT_TRUE(f.evicted.empty());
}

TEST(FbCache, CloseCountEqualsInsertsMinusLive) {
    Fixture f;
    FbCache c = f.make(4);
    for (uint32_t id = 1; id <= 100; ++id)
        c.insert(id, 1000 + static_cast<int>(id), FbMeta{});
    EXPECT_EQ(f.closed.size(), 96u);
    EXPECT_EQ(c.size(), 4u);
}

TEST(FbCache, MoveTransfersOwnershipClosesOnce) {
    std::vector<int> closed;
    {
        std::optional<FbCache> src(std::in_place, 4, [&](int fd) { closed.push_back(fd); });
        src->insert(1, 100);
        src->insert(2, 101);
        FbCache dst(std::move(*src));
        EXPECT_EQ(src->size(), 0u);
        src.reset();
        EXPECT_TRUE(closed.empty()); // moved-from cache closes nothing
        EXPECT_EQ(dst.size(), 2u);
        EXPECT_EQ(dst.find(1)->fd, 100);
    }
    std::sort(closed.begin(), closed.end());
    EXPECT_EQ(closed, (std::vector<int>{100, 101})); // each fd exactly once
}

TEST(FbCache, ZeroCapacityClampsToOne) {
    Fixture f;
    FbCache c = f.make(0);
    c.insert(1, 100);
    c.insert(2, 101);
    EXPECT_EQ(c.size(), 1u);
    EXPECT_EQ(f.evicted, std::vector<uint32_t>{1});
    EXPECT_EQ(f.closed, std::vector<int>{100});
    EXPECT_NE(c.find(2), nullptr);
}
