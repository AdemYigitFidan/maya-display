#include <gtest/gtest.h>

#include <string>

#include "result.hpp"

using maya::Err;
using maya::Ok;
using maya::Result;

TEST(Result, OkValue) {
    Result<int> r = Ok(42);
    EXPECT_TRUE(r.ok());
    EXPECT_TRUE(static_cast<bool>(r));
    EXPECT_EQ(r.value(), 42);
}

TEST(Result, ErrValue) {
    Result<int> r = Err(7, "boom");
    EXPECT_FALSE(r.ok());
    EXPECT_FALSE(static_cast<bool>(r));
    EXPECT_EQ(r.error().code, 7);
    EXPECT_EQ(r.error().message, "boom");
}

TEST(Result, MoveOutValue) {
    Result<std::string> r = Ok(std::string("hello"));
    std::string s = std::move(r).value();
    EXPECT_EQ(s, "hello");
}

TEST(Result, VoidOk) {
    Result<void> r = Ok();
    EXPECT_TRUE(r.ok());
    EXPECT_TRUE(static_cast<bool>(r));
}

TEST(Result, VoidErr) {
    Result<void> r = Err(3, "bad");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error().code, 3);
    EXPECT_EQ(r.error().message, "bad");
}

TEST(ResultDeathTest, ValueOnErrorAborts) {
    Result<int> r = Err(1, "x");
    EXPECT_DEATH((void)r.value(), "Result::value\\(\\) on error");
}
