#include <gtest/gtest.h>

#include "core/decoder_policy.hpp"
#include "core/input_index.hpp"

using namespace maya::client;

TEST(InputIndex, PackUnpackRoundTrip) {
    const uint64_t p = pack_input_index(7, 0xDEADBEEFu);
    EXPECT_EQ(unpack_input_index(p), 7);
    EXPECT_EQ(unpack_input_generation(p), 0xDEADBEEFu);
    EXPECT_NE(p, kNoInputIndex);
}

TEST(InputIndex, GenerationFilter) {
    const uint64_t p = pack_input_index(3, 5);
    EXPECT_TRUE(input_index_current(p, 5));
    EXPECT_FALSE(input_index_current(p, 6));
    EXPECT_FALSE(input_index_current(kNoInputIndex, 5));
}

TEST(Recovery, RequireKeyRestoresWait) {
    RecoveryPolicy p;
    ASSERT_TRUE(p.allow_au(true));
    ASSERT_FALSE(p.need_key());
    p.require_key();
    EXPECT_TRUE(p.need_key());
    EXPECT_FALSE(p.allow_au(false));
    EXPECT_TRUE(p.allow_au(true));
}
