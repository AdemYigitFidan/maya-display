#include <gtest/gtest.h>
#include <unistd.h>

#include <utility>

#include "unique_fd.hpp"

using maya::UniqueFd;

namespace {
// After the write end is closed, read() returns 0 (EOF).
bool write_end_closed(int rfd) {
    char c;
    return ::read(rfd, &c, 1) == 0;
}
} // namespace

TEST(UniqueFd, DefaultIsInvalid) {
    UniqueFd fd;
    EXPECT_EQ(fd.get(), -1);
    EXPECT_FALSE(static_cast<bool>(fd));
}

TEST(UniqueFd, ClosesOnDestruction) {
    int p[2];
    ASSERT_EQ(::pipe(p), 0);
    UniqueFd rd(p[0]);
    {
        UniqueFd wr(p[1]);
        EXPECT_TRUE(static_cast<bool>(wr));
        EXPECT_EQ(wr.get(), p[1]);
    }
    EXPECT_TRUE(write_end_closed(rd.get()));
}

TEST(UniqueFd, MoveTransfersOwnership) {
    int p[2];
    ASSERT_EQ(::pipe(p), 0);
    UniqueFd rd(p[0]);
    UniqueFd a(p[1]);
    UniqueFd b(std::move(a));
    EXPECT_EQ(a.get(), -1);
    EXPECT_EQ(b.get(), p[1]);
    UniqueFd c;
    c = std::move(b);
    EXPECT_EQ(b.get(), -1);
    EXPECT_EQ(c.get(), p[1]);
    c.reset();
    EXPECT_TRUE(write_end_closed(rd.get()));
}

TEST(UniqueFd, ReleaseDoesNotClose) {
    int p[2];
    ASSERT_EQ(::pipe(p), 0);
    UniqueFd rd(p[0]);
    int raw;
    {
        UniqueFd wr(p[1]);
        raw = wr.release();
        EXPECT_EQ(wr.get(), -1);
    }
    EXPECT_EQ(raw, p[1]);
    EXPECT_EQ(::write(raw, "x", 1), 1); // still open
    ::close(raw);
}

TEST(UniqueFd, ResetClosesPrevious) {
    int p[2], q[2];
    ASSERT_EQ(::pipe(p), 0);
    ASSERT_EQ(::pipe(q), 0);
    UniqueFd rp(p[0]), rq(q[0]);
    UniqueFd w(p[1]);
    w.reset(q[1]);
    EXPECT_TRUE(write_end_closed(rp.get()));
    EXPECT_EQ(w.get(), q[1]);
}
