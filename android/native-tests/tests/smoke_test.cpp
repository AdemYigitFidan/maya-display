#include <gtest/gtest.h>

#include "maya_proto.h"

TEST(Smoke, ProtoHeaderSize) {
  EXPECT_EQ(sizeof(MayaMsgHeader), 24u);
  EXPECT_EQ(MAYA_PORT_VIDEO, 27183u);
}
